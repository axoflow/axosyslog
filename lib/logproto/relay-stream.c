/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * As an additional exemption you are allowed to compile & link against the
 * OpenSSL libraries as published by the OpenSSL project. See the file
 * COPYING for details.
 *
 */
#include "logproto/relay-stream.h"
#include "host-id.h"

/* the base of the streams we receive */
typedef struct _ReceivedStream
{
  guint64 id;

  /* the messages before this one were either received or reported as lost */
  guint64 settled_until;

  /* in the idle queue of the table, if nobody uses the stream */
  GList idle_link;
} ReceivedStream;

typedef struct _ReceivedStreamTable
{
  GHashTable *streams;

  /* the first one is idle for the longest time */
  GQueue idle_streams;
} ReceivedStreamTable;

typedef struct _RelayStream
{
  ReceivedStream super;

  /* the runs which are not settled yet, ordered by their first message */
  GQueue runs;
} RelayStream;

struct _RelayStreamRun
{
  RelayStream *stream;
  guint64 start;
  guint64 end;
  gboolean ended;
};

struct _RelayDatagramStream
{
  ReceivedStream super;

  /* protected by streams_lock, everything else is by lock */
  gint users;
  GMutex lock;

  /* one bit for each message, at its number modulo RELAY_DATAGRAM_WINDOW.
   * Only set for the ones that were received but are not settled yet. */
  guint64 received[RELAY_DATAGRAM_WINDOW / 64];

  /* follows the last message received */
  guint64 end;

  /* the value of end at the time of the checkpoint: everything before this is
   * late, once enough time has elapsed */
  guint64 checkpoint;
  time_t checkpoint_time;

  /* the number of the last message or heartbeat that was too far ahead, 0 if none */
  guint64 jump;
  RelayUniqid jump_uniqid;
  gboolean is_jump_received;

  /* when the sender received the last message before end, checkpoint and
   * settled_until respectively, the latter may be an earlier one too */
  guint64 end_usec;
  guint64 checkpoint_usec;
  guint64 settled_usec;

  /* the one with the highest number so far */
  RelayMessage last;

  /* The messages around the gaps: the one before the first gap that is not
   * settled yet, and the one after the last gap.  gap_start is the number of
   * the first missing message. */
  guint64 gap_start;
  RelayMessage before_gap;
  RelayMessage after_gap;
};

/* these are only used when a connection is opened, closed or broken, or when a
 * socket gets to know a new sender */
static GMutex streams_lock;
static GHashTable *sent_streams;
static ReceivedStreamTable received_streams;
static ReceivedStreamTable received_datagram_streams;

/* Starts from a random value, so that the numbering is not mistaken for that
 * of a previous run or of a cloned host with the same host ID. */
static guint32 last_connection_id;

static guint64
_generate_stream_id(void)
{
  if (++last_connection_id == 0)
    last_connection_id = 1;

  return ((guint64) host_id_get() << 32) | last_connection_id;
}

void
relay_stream_acquire(const gchar *name, RelaySequence *next)
{
  gpointer stored_name, stored_next;

  /* removed while in use, so that two connections never use the same numbers */
  g_mutex_lock(&streams_lock);
  if (g_hash_table_steal_extended(sent_streams, name, &stored_name, &stored_next))
    {
      *next = *(RelaySequence *) stored_next;
      g_free(stored_name);
      g_free(stored_next);
    }
  else
    {
      next->stream_id = _generate_stream_id();
      next->number = 1;
    }
  g_mutex_unlock(&streams_lock);
}

void
relay_stream_release(const gchar *name, const RelaySequence *next)
{
  g_mutex_lock(&streams_lock);
  g_hash_table_replace(sent_streams, g_strdup(name), g_memdup2(next, sizeof(*next)));
  g_mutex_unlock(&streams_lock);
}

static void
_table_init(ReceivedStreamTable *self, GDestroyNotify free_stream)
{
  self->streams = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, free_stream);
  g_queue_init(&self->idle_streams);
}

static void
_table_deinit(ReceivedStreamTable *self)
{
  g_clear_pointer(&self->streams, g_hash_table_unref);
  g_queue_init(&self->idle_streams);
}

static void
_table_insert(ReceivedStreamTable *self, ReceivedStream *stream, const RelaySequence *first)
{
  stream->id = first->stream_id;
  stream->settled_until = first->number;
  stream->idle_link.data = stream;
  g_hash_table_insert(self->streams, &stream->id, stream);
}

static void
_table_set_idle(ReceivedStreamTable *self, ReceivedStream *stream)
{
  g_queue_push_tail_link(&self->idle_streams, &stream->idle_link);
  if (self->idle_streams.length <= RELAY_STREAM_MAX_IDLE)
    return;

  ReceivedStream *oldest = g_queue_pop_head_link(&self->idle_streams)->data;
  g_hash_table_remove(self->streams, &oldest->id);
}

static void
_table_set_active(ReceivedStreamTable *self, ReceivedStream *stream)
{
  g_queue_unlink(&self->idle_streams, &stream->idle_link);
}

static void
_free_stream(gpointer s)
{
  RelayStream *self = (RelayStream *) s;

  g_list_free_full(self->runs.head, g_free);
  g_free(self);
}

static RelayStream *
_get_active_stream(const RelaySequence *first)
{
  RelayStream *self = g_hash_table_lookup(received_streams.streams, &first->stream_id);

  if (self)
    {
      if (g_queue_is_empty(&self->runs))
        _table_set_active(&received_streams, &self->super);
      return self;
    }

  self = g_new0(RelayStream, 1);
  g_queue_init(&self->runs);
  _table_insert(&received_streams, &self->super, first);
  return self;
}

static guint64
_settle(RelayStream *self)
{
  RelayStreamRun *run;
  guint64 lost = 0;

  while ((run = g_queue_peek_head(&self->runs)))
    {
      if (run->start > self->super.settled_until)
        {
          lost += run->start - self->super.settled_until;
          self->super.settled_until = run->start;
        }
      if (!run->ended)
        return lost;

      /* may be behind, if the sender had to repeat some of the messages */
      self->super.settled_until = MAX(self->super.settled_until, run->end);
      g_free(g_queue_pop_head(&self->runs));
    }

  _table_set_idle(&received_streams, &self->super);
  return lost;
}

static gint
_compare_runs(gconstpointer a, gconstpointer b, gpointer user_data)
{
  const RelayStreamRun *run_a = a, *run_b = b;

  return (run_a->start > run_b->start) - (run_a->start < run_b->start);
}

guint64
relay_stream_start_run(const RelaySequence *first, RelayStreamRun **run)
{
  RelayStreamRun *self = g_new0(RelayStreamRun, 1);

  self->start = first->number;

  g_mutex_lock(&streams_lock);
  self->stream = _get_active_stream(first);
  g_queue_insert_sorted(&self->stream->runs, self, _compare_runs, NULL);
  guint64 lost = _settle(self->stream);
  g_mutex_unlock(&streams_lock);

  *run = self;
  return lost;
}

guint64
relay_stream_end_run(RelayStreamRun *self, guint64 end)
{
  g_mutex_lock(&streams_lock);
  self->end = end;
  self->ended = TRUE;
  guint64 lost = _settle(self->stream);
  g_mutex_unlock(&streams_lock);

  return lost;
}

static void
_free_datagram_stream(gpointer s)
{
  RelayDatagramStream *self = (RelayDatagramStream *) s;

  g_mutex_clear(&self->lock);
  g_free(self);
}

RelayDatagramStream *
relay_datagram_stream_acquire(const RelaySequence *first, time_t now)
{
  g_mutex_lock(&streams_lock);
  RelayDatagramStream *self = g_hash_table_lookup(received_datagram_streams.streams, &first->stream_id);
  if (!self)
    {
      self = g_new0(RelayDatagramStream, 1);
      g_mutex_init(&self->lock);
      self->end = self->checkpoint = first->number;
      self->checkpoint_time = now;
      _table_insert(&received_datagram_streams, &self->super, first);
    }
  else if (self->users == 0)
    _table_set_active(&received_datagram_streams, &self->super);
  self->users++;
  g_mutex_unlock(&streams_lock);

  return self;
}

/* the messages missing at this point may still arrive on another socket or
 * after a reload, so it's up to the next user to settle them */
void
relay_datagram_stream_release(RelayDatagramStream *self)
{
  g_mutex_lock(&streams_lock);
  if (--self->users == 0)
    _table_set_idle(&received_datagram_streams, &self->super);
  g_mutex_unlock(&streams_lock);
}

static void
_merge_loss(RelayLoss *self, const RelayLoss *other)
{
  if (self->count == 0)
    {
      *self = *other;
      return;
    }

  self->count += other->count;
  if (other->first < self->first)
    {
      self->first = other->first;
      self->previous = other->previous;
    }
  if (other->last > self->last)
    {
      self->last = other->last;
      self->next = other->next;
    }
  self->after_usec = MIN(self->after_usec, other->after_usec);
  self->before_usec = MAX(self->before_usec, other->before_usec);
}

static void
_add_missing(RelayLoss *self, guint64 first, guint64 last, guint64 count)
{
  if (self->count == 0)
    self->first = first;
  self->last = last;
  self->count += count;
}

static void
_add_neighbours(RelayLoss *self, const RelayDatagramStream *stream)
{
  if (stream->last.number < self->first)
    self->previous = stream->last;
  else if (stream->before_gap.number < self->first)
    self->previous = stream->before_gap;

  if (stream->after_gap.number > self->last)
    self->next = stream->after_gap;
}

/* To be called before anything is settled because of this message, so that it
 * can be reported as the one after the lost ones. */
static inline void
_track_gaps(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid)
{
  if (number <= self->last.number)
    return;

  RelayMessage message = { .number = number, .uniqid = *uniqid };
  if (number != self->last.number + 1)
    {
      if (self->gap_start < self->super.settled_until)
        {
          self->gap_start = self->last.number + 1;
          self->before_gap = self->last;
        }
      self->after_gap = message;
    }
  self->last = message;
}

/* @before_usec belongs to a message that is not older than the ones before @until */
static void
_settle_datagrams(RelayDatagramStream *self, guint64 until, guint64 before_usec, RelayLoss *loss)
{
  guint64 *settled_until = &self->super.settled_until;
  RelayLoss lost = { .after_usec = self->settled_usec, .before_usec = before_usec };

  while (*settled_until < MIN(until, self->end))
    {
      guint64 *word = &self->received[*settled_until / 64 % G_N_ELEMENTS(self->received)];
      guint first_bit = *settled_until % 64;
      guint count = MIN(64 - first_bit, MIN(until, self->end) - *settled_until);
      guint64 mask = (G_MAXUINT64 >> (64 - count)) << first_bit;
      guint64 missing = ~*word & mask;

      if (missing)
        {
          guint64 word_start = *settled_until - first_bit;

          _add_missing(&lost, word_start + __builtin_ctzll(missing), word_start + 63 - __builtin_clzll(missing),
                       __builtin_popcountll(missing));
        }
      *word &= ~mask;
      *settled_until += count;
    }

  if (*settled_until < until)
    {
      /* nothing was received from here */
      _add_missing(&lost, *settled_until, until - 1, until - *settled_until);
      *settled_until = until;
    }

  if (lost.count > 0)
    {
      _add_neighbours(&lost, self);
      _merge_loss(loss, &lost);
    }
  if (*settled_until >= self->checkpoint)
    self->settled_usec = self->checkpoint_usec;
}

/* @number is not settled yet.  Without @uniqid it was not received, but it is the next one. */
static void
_register_datagram(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec, RelayLoss *loss)
{
  guint64 end = number;

  if (uniqid)
    _track_gaps(self, number, uniqid);

  /* make room for an entire word, so that this is not needed for each message */
  if (number - self->super.settled_until >= RELAY_DATAGRAM_WINDOW)
    _settle_datagrams(self, ((number - RELAY_DATAGRAM_WINDOW) / 64 + 1) * 64, usec, loss);

  if (uniqid)
    {
      self->received[number / 64 % G_N_ELEMENTS(self->received)] |= G_GUINT64_CONSTANT(1) << (number % 64);
      end++;
    }
  if (end >= self->end)
    {
      self->end = end;
      self->end_usec = usec;
    }
}

static inline gboolean
_is_too_far_ahead(guint64 end, guint64 number)
{
  return number > end && number - end >= RELAY_DATAGRAM_WINDOW;
}

static inline gboolean
_is_jump_confirmed(RelayDatagramStream *self, guint64 number, gboolean is_received)
{
  if (self->jump == 0)
    return FALSE;

  /* a datagram may be duplicated, but each heartbeat is sent on its own */
  if (number == self->jump && is_received && self->is_jump_received)
    return FALSE;

  return !_is_too_far_ahead(self->jump, number) && !_is_too_far_ahead(number, self->jump);
}

static void
_handle_jump(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec, RelayLoss *loss)
{
  if (!_is_jump_confirmed(self, number, uniqid != NULL))
    {
      self->jump = number;
      self->is_jump_received = uniqid != NULL;
      if (uniqid)
        self->jump_uniqid = *uniqid;
      return;
    }

  /* the lower one comes first, as everything too far behind it gets settled */
  if (number < self->jump)
    _register_datagram(self, number, uniqid, usec, loss);
  _register_datagram(self, self->jump, self->is_jump_received ? &self->jump_uniqid : NULL, usec, loss);
  if (number >= self->jump)
    _register_datagram(self, number, uniqid, usec, loss);
  self->jump = 0;
}

/* @uniqid is NULL for a heartbeat */
static inline void
_receive_datagram(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec, RelayLoss *loss)
{
  g_mutex_lock(&self->lock);

  if (G_UNLIKELY(self->end_usec == 0))
    self->end_usec = self->checkpoint_usec = self->settled_usec = usec;

  if (G_UNLIKELY(_is_too_far_ahead(self->end, number)))
    _handle_jump(self, number, uniqid, usec, loss);
  else if (number >= self->super.settled_until)
    _register_datagram(self, number, uniqid, usec, loss);
  /* otherwise it is too late */

  g_mutex_unlock(&self->lock);
}

void
relay_datagram_stream_receive(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid,
                              guint64 recvd_usec, RelayLoss *loss)
{
  _receive_datagram(self, number, uniqid, recvd_usec, loss);
}

void
relay_datagram_stream_receive_heartbeat(RelayDatagramStream *self, guint64 next_number, guint64 sent_usec,
                                        RelayLoss *loss)
{
  _receive_datagram(self, next_number, NULL, sent_usec, loss);
}

gboolean
relay_datagram_stream_expire(RelayDatagramStream *self, time_t now, RelayLoss *loss)
{
  g_mutex_lock(&self->lock);

  /* the clock may have been set back too */
  if (now < self->checkpoint_time || now - self->checkpoint_time >= RELAY_DATAGRAM_MAX_DELAY)
    {
      _settle_datagrams(self, self->checkpoint, self->checkpoint_usec, loss);
      self->checkpoint = self->end;
      self->checkpoint_usec = self->end_usec;
      self->checkpoint_time = now;
    }
  gboolean is_unsettled = self->super.settled_until < self->end;
  g_mutex_unlock(&self->lock);

  return is_unsettled;
}

void
relay_stream_global_init(void)
{
  sent_streams = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  _table_init(&received_streams, _free_stream);
  _table_init(&received_datagram_streams, _free_datagram_stream);
  last_connection_id = g_random_int();
}

void
relay_stream_global_deinit(void)
{
  g_clear_pointer(&sent_streams, g_hash_table_unref);
  _table_deinit(&received_streams);
  _table_deinit(&received_datagram_streams);
}
