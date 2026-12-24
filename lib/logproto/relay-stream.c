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

  /* the number of the last message that was too far ahead, 0 if none */
  guint64 jump;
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

static guint64
_settle_datagrams(RelayDatagramStream *self, guint64 until)
{
  guint64 *settled_until = &self->super.settled_until;
  guint64 lost = 0;

  while (*settled_until < MIN(until, self->end))
    {
      guint64 *word = &self->received[*settled_until / 64 % G_N_ELEMENTS(self->received)];
      guint first_bit = *settled_until % 64;
      guint count = MIN(64 - first_bit, MIN(until, self->end) - *settled_until);
      guint64 mask = (G_MAXUINT64 >> (64 - count)) << first_bit;

      lost += count - __builtin_popcountll(*word & mask);
      *word &= ~mask;
      *settled_until += count;
    }

  if (*settled_until < until)
    {
      /* nothing was received from here */
      lost += until - *settled_until;
      *settled_until = until;
    }
  return lost;
}

/* @number is not settled yet */
static guint64
_register_datagram(RelayDatagramStream *self, guint64 number)
{
  guint64 lost = 0;

  /* make room for an entire word, so that this is not needed for each message */
  if (number - self->super.settled_until >= RELAY_DATAGRAM_WINDOW)
    lost = _settle_datagrams(self, ((number - RELAY_DATAGRAM_WINDOW) / 64 + 1) * 64);

  self->received[number / 64 % G_N_ELEMENTS(self->received)] |= G_GUINT64_CONSTANT(1) << (number % 64);
  self->end = MAX(self->end, number + 1);
  return lost;
}

static inline gboolean
_is_too_far_ahead(guint64 end, guint64 number)
{
  return number > end && number - end >= RELAY_DATAGRAM_WINDOW;
}

static inline gboolean
_is_jump_confirmed(RelayDatagramStream *self, guint64 number)
{
  if (self->jump == 0)
    return FALSE;

  /* a datagram may be duplicated */
  if (number == self->jump)
    return FALSE;

  return !_is_too_far_ahead(self->jump, number) && !_is_too_far_ahead(number, self->jump);
}

static guint64
_handle_jump(RelayDatagramStream *self, guint64 number)
{
  guint64 lost = 0;

  if (!_is_jump_confirmed(self, number))
    {
      self->jump = number;
      return 0;
    }

  /* the lower one comes first, as everything too far behind it gets settled */
  if (number < self->jump)
    lost += _register_datagram(self, number);
  lost += _register_datagram(self, self->jump);
  if (number > self->jump)
    lost += _register_datagram(self, number);
  self->jump = 0;
  return lost;
}

guint64
relay_datagram_stream_receive(RelayDatagramStream *self, guint64 number)
{
  guint64 lost = 0;

  g_mutex_lock(&self->lock);

  if (G_UNLIKELY(_is_too_far_ahead(self->end, number)))
    lost = _handle_jump(self, number);
  else if (number >= self->super.settled_until)
    lost = _register_datagram(self, number);
  /* otherwise it is too late */

  g_mutex_unlock(&self->lock);

  return lost;
}

guint64
relay_datagram_stream_expire(RelayDatagramStream *self, time_t now)
{
  guint64 lost = 0;

  g_mutex_lock(&self->lock);

  /* the clock may have been set back too */
  if (now < self->checkpoint_time || now - self->checkpoint_time >= RELAY_DATAGRAM_MAX_DELAY)
    {
      lost = _settle_datagrams(self, self->checkpoint);
      self->checkpoint = self->end;
      self->checkpoint_time = now;
    }
  g_mutex_unlock(&self->lock);

  return lost;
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
