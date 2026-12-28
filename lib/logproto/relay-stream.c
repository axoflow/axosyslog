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
#include "messages.h"
#include "persistable-state-header.h"

#include <string.h>

/* the base of the streams we receive */
typedef struct _ReceivedStream
{
  guint64 id;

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

  /* the messages before this one were either received or reported as lost */
  guint64 settled_until;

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

/* The last stream we have sent to a server, stored in the persist file. */
typedef struct _SentStreamState
{
  PersistableStateHeader header;
  guint8 __padding[2];

  /* 0 if the entry is unused */
  guint32 connection_id;

  /* that of the stream which has started the numbering */
  guint32 original_connection_id;
  guint32 __padding2;
  guint64 next_number;
} SentStreamState;

/* what we know about a stream apart from its messages */
typedef struct _DatagramStreamInfo
{
  /* 0 if the entry is unused */
  guint64 id;

  /* the one that this stream continues and the one that has started the
   * numbering, may be the stream itself */
  guint64 previous_id;
  guint64 original_id;

  /* seconds since the UNIX epoch, 0 if unknown */
  guint64 last_received;

  /* the hash of the name of who received that and the address it came from */
  guint32 receiver;
  guint8 __padding[4];
  gchar peer_address[MAX_SOCKADDR_STRING];
} DatagramStreamInfo;

/* The part of a stream that is needed after a restart too, stored in the
 * persist file.  That is a memory mapped file, so whatever is changed here is
 * saved already. */
typedef struct _DatagramStreamState
{
  PersistableStateHeader header;
  guint8 __padding[6];

  DatagramStreamInfo info;

  /* the messages before this one were either received or reported as lost */
  guint64 settled_until;

  /* follows the last message received */
  guint64 end;

  /* when the sender received the last message before end and settled_until
   * respectively, the latter may be an earlier one too */
  guint64 end_usec;
  guint64 settled_usec;

  /* the one with the highest number so far */
  RelayMessage last;

  /* The messages around the gaps: the one before the first gap that is not
   * settled yet, and the one after the last gap.  gap_start is the number of
   * the first missing message. */
  guint64 gap_start;
  RelayMessage before_gap;
  RelayMessage after_gap;

  /* one bit for each message, at its number modulo RELAY_DATAGRAM_WINDOW.
   * Only set for the ones that were received but are not settled yet. */
  guint64 received[RELAY_DATAGRAM_WINDOW / 64];
} DatagramStreamState;

struct _RelayDatagramStream
{
  ReceivedStream super;

  /* the same as in the state, these never change */
  guint64 previous_id;
  guint64 original_id;
  guint64 first_number;

  /* protected by streams_lock, everything else is by lock */
  gint users;

  /* These only change with both locks held, except if there are no users, so
   * it takes one of them to read them.  Whoever needs both must start with
   * the lock of the stream if that is not checked yet, and with streams_lock
   * otherwise. */

  /* we know which was the first message to be sent to us */
  gboolean is_checked;

  /* the stream that has taken over the state of this one, 0 if none */
  guint64 successor_id;

  /* 0 if the stream is not checked yet or there was no room for it in the
   * persist file */
  PersistEntryHandle handle;

  GMutex lock;

  /* On the heap without a handle.  Otherwise only valid with the lock held, as
   * the file may be mapped to another address when it grows.  NULL if a
   * successor has taken it over. */
  DatagramStreamState *state;

  /* the value of end at the time of the checkpoint: everything before this is
   * late, once enough time has elapsed */
  guint64 checkpoint;
  guint64 checkpoint_usec;
  time_t checkpoint_time;

  /* The number of the last message or heartbeat that was too far ahead, 0 if
   * none.  If the stream is not checked yet, then it is the very first one
   * and also needs streams_lock to be changed. */
  guint64 jump;
  guint64 jump_usec;
  RelayUniqid jump_uniqid;
  gboolean is_jump_received;
};

/* the entries of the persist file, persist_state is NULL if we don't have it */
static struct
{
  PersistState *persist_state;
  PersistEntryHandle handles[RELAY_DATAGRAM_MAX_SAVED_STREAMS];
  RelayDatagramStream *streams[RELAY_DATAGRAM_MAX_SAVED_STREAMS];
} datagram_entries;

/* these are only used when a connection is opened, closed or broken, or when a
 * socket gets to know a new sender */
static GMutex streams_lock;
static GHashTable *sent_streams;

/* the entries of the streams loaded from the persist file since we were started */
static GHashTable *saved_streams;
static ReceivedStreamTable received_streams;
static ReceivedStreamTable received_datagram_streams;

/* Starts from a random value, so that the stream is not mistaken for that of a
 * previous run or of a cloned host with the same host ID. */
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
      memset(next, 0, sizeof(*next));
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

/* Returns the entry @name, a zeroed one if it didn't exist, 0 on failure.  Must
 * not be called with a lock held: allocation may have to wait until all other
 * threads unmap their entries. */
static PersistEntryHandle
_get_entry(PersistState *persist_state, const gchar *name, gsize expected_size)
{
  gsize size;
  guint8 version;
  PersistEntryHandle handle = persist_state_lookup_entry(persist_state, name, &size, &version);

  if (handle && size == expected_size)
    return handle;

  handle = persist_state_alloc_entry(persist_state, name, expected_size);
  if (handle)
    {
      memset(persist_state_map_entry(persist_state, handle), 0, expected_size);
      persist_state_unmap_entry(persist_state, handle);
    }
  return handle;
}

static gboolean
_is_header_valid(const PersistableStateHeader *header)
{
  return header->version == 0 && header->big_endian == (G_BYTE_ORDER == G_BIG_ENDIAN);
}

static gchar *
_format_entry_name(const gchar *stream_name)
{
  return g_strdup_printf("relay-udp.destination(%s)", stream_name);
}

/* Whatever is in the persist file may be older than what was already sent,
 * e.g. if it was restored from a backup.  With an ID of its own the numbers of
 * this stream are not mistaken for the ones used earlier. */
static void
_continue_saved_stream(const SentStreamState *state, const gchar *name)
{
  if (state->connection_id == 0 || !_is_header_valid(&state->header))
    return;

  g_mutex_lock(&streams_lock);
  RelaySequence next =
  {
    .stream_id = _generate_stream_id(),
    .number = state->next_number,
    .previous_connection_id = state->connection_id,
    .original_connection_id = state->original_connection_id,
    .first_number = state->next_number,
  };
  g_mutex_unlock(&streams_lock);

  /* as if it was released by the previous connection */
  relay_stream_release(name, &next);
}

PersistEntryHandle
relay_stream_load(PersistState *persist_state, const gchar *name)
{
  /* from now on what we have in memory is what counts */
  PersistEntryHandle handle = GPOINTER_TO_UINT(g_hash_table_lookup(saved_streams, name));
  if (handle)
    return handle;

  gchar *entry_name = _format_entry_name(name);
  handle = _get_entry(persist_state, entry_name, sizeof(SentStreamState));
  g_free(entry_name);
  if (!handle)
    {
      msg_error("Unable to allocate space in the persist file for a stream of transport(relay-udp)",
                evt_tag_str("name", name));
      return 0;
    }

  _continue_saved_stream(persist_state_map_entry(persist_state, handle), name);
  persist_state_unmap_entry(persist_state, handle);
  g_hash_table_insert(saved_streams, g_strdup(name), GUINT_TO_POINTER(handle));
  return handle;
}

void
relay_stream_save(PersistState *persist_state, PersistEntryHandle handle, const RelaySequence *next)
{
  SentStreamState *state = persist_state_map_entry(persist_state, handle);

  state->header.big_endian = G_BYTE_ORDER == G_BIG_ENDIAN;
  state->connection_id = (guint32) next->stream_id;
  state->original_connection_id = next->original_connection_id ? : state->connection_id;
  state->next_number = next->number;
  persist_state_unmap_entry(persist_state, handle);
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
_table_insert(ReceivedStreamTable *self, ReceivedStream *stream, guint64 id)
{
  stream->id = id;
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
  self->settled_until = first->number;
  _table_insert(&received_streams, &self->super, first->stream_id);
  return self;
}

static guint64
_settle(RelayStream *self)
{
  RelayStreamRun *run;
  guint64 lost = 0;

  while ((run = g_queue_peek_head(&self->runs)))
    {
      if (run->start > self->settled_until)
        {
          lost += run->start - self->settled_until;
          self->settled_until = run->start;
        }
      if (!run->ended)
        return lost;

      /* may be behind, if the sender had to repeat some of the messages */
      self->settled_until = MAX(self->settled_until, run->end);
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

  if (self->handle)
    {
      /* what is in the persist file is left there until the entry is needed */
      for (gint i = 0; i < RELAY_DATAGRAM_MAX_SAVED_STREAMS; i++)
        {
          if (datagram_entries.streams[i] == self)
            datagram_entries.streams[i] = NULL;
        }
    }
  else
    g_free(self->state);
  g_mutex_clear(&self->lock);
  g_free(self);
}

static RelayDatagramStream *
_create_datagram_stream(const DatagramStreamInfo *info)
{
  RelayDatagramStream *self = g_new0(RelayDatagramStream, 1);

  g_mutex_init(&self->lock);
  self->previous_id = info->previous_id;
  self->original_id = info->original_id;
  _table_insert(&received_datagram_streams, &self->super, info->id);
  return self;
}

static inline void
_lock_datagram_stream(RelayDatagramStream *self)
{
  g_mutex_lock(&self->lock);
  if (self->handle)
    self->state = persist_state_map_entry(datagram_entries.persist_state, self->handle);
}

static inline void
_unlock_datagram_stream(RelayDatagramStream *self)
{
  if (self->handle)
    {
      persist_state_unmap_entry(datagram_entries.persist_state, self->handle);
      self->state = NULL;
    }
  g_mutex_unlock(&self->lock);
}

/* The ones with a handle have no users, see _find_entry().  @self doesn't have
 * any either, or its lock is held. */
static void
_move_state_to_entry(RelayDatagramStream *self, gint index)
{
  PersistEntryHandle handle = datagram_entries.handles[index];
  DatagramStreamState *state = persist_state_map_entry(datagram_entries.persist_state, handle);
  RelayDatagramStream *previous = datagram_entries.streams[index];

  if (previous)
    {
      previous->handle = 0;
      previous->state = g_memdup2(state, sizeof(*state));
    }
  *state = *self->state;
  persist_state_unmap_entry(datagram_entries.persist_state, handle);

  g_free(self->state);
  self->state = NULL;
  self->handle = handle;
  datagram_entries.streams[index] = self;
}

/* returns -1 if all of them are in use */
static gint
_find_entry(void)
{
  gint oldest = -1;

  for (gint i = 0; i < RELAY_DATAGRAM_MAX_SAVED_STREAMS; i++)
    {
      if (!datagram_entries.streams[i])
        return i;
    }

  for (GList *l = received_datagram_streams.idle_streams.head; l && oldest < 0; l = l->next)
    {
      if (!((RelayDatagramStream *) l->data)->handle)
        continue;

      for (oldest = 0; datagram_entries.streams[oldest] != l->data;)
        oldest++;
    }
  return oldest;
}

static void
_save_datagram_stream(RelayDatagramStream *self)
{
  if (!datagram_entries.persist_state)
    return;

  gint index = _find_entry();
  if (index >= 0)
    _move_state_to_entry(self, index);
}

static gboolean
_is_state_usable(const DatagramStreamState *state)
{
  /* the last condition may not be met after a power failure */
  return state->info.id != 0 && _is_header_valid(&state->header) &&
         state->end >= state->settled_until && state->end - state->settled_until <= RELAY_DATAGRAM_WINDOW;
}

static void
_load_datagram_stream(gint index)
{
  PersistEntryHandle handle = datagram_entries.handles[index];
  DatagramStreamState *state = persist_state_map_entry(datagram_entries.persist_state, handle);

  if (_is_state_usable(state) && !g_hash_table_lookup(received_datagram_streams.streams, &state->info.id))
    {
      RelayDatagramStream *self = _create_datagram_stream(&state->info);

      /* checkpoint_time is zero, so the ones already missing when we stopped
       * are not waited for any longer */
      self->checkpoint = state->end;
      self->checkpoint_usec = state->end_usec;
      self->is_checked = TRUE;
      self->handle = handle;
      datagram_entries.streams[index] = self;
      _table_set_idle(&received_datagram_streams, &self->super);
    }
  persist_state_unmap_entry(datagram_entries.persist_state, handle);
}

static gboolean
_prepare_entry(PersistState *persist_state, gint index)
{
  gchar name[64];

  g_snprintf(name, sizeof(name), "relay-udp.stream(%d)", index);
  datagram_entries.handles[index] = _get_entry(persist_state, name, sizeof(DatagramStreamState));
  return datagram_entries.handles[index] != 0;
}

gboolean
relay_datagram_streams_restart_with_state(PersistState *persist_state)
{
  if (datagram_entries.persist_state == persist_state)
    return TRUE;

  for (gint i = 0; i < RELAY_DATAGRAM_MAX_SAVED_STREAMS; i++)
    {
      if (!_prepare_entry(persist_state, i))
        {
          msg_error("Unable to allocate space in the persist file for the streams of transport(relay-udp)");
          return FALSE;
        }
    }

  g_mutex_lock(&streams_lock);
  datagram_entries.persist_state = persist_state;
  for (gint i = 0; i < RELAY_DATAGRAM_MAX_SAVED_STREAMS; i++)
    _load_datagram_stream(i);
  g_mutex_unlock(&streams_lock);
  return TRUE;
}

static inline guint64
_get_stream_id(guint64 id_on_same_host, guint32 connection_id)
{
  return (id_on_same_host >> 32 << 32) | connection_id;
}

/* until we know better, all messages are expected since the start of the numbering */
static RelayDatagramStream *
_create_new_datagram_stream(const RelaySequence *first, time_t now)
{
  DatagramStreamState *state = g_new0(DatagramStreamState, 1);

  state->header.big_endian = G_BYTE_ORDER == G_BIG_ENDIAN;
  state->info.id = state->info.original_id = first->stream_id;
  if (first->previous_connection_id)
    {
      state->info.previous_id = _get_stream_id(first->stream_id, first->previous_connection_id);
      state->info.original_id = _get_stream_id(first->stream_id, first->original_connection_id);
    }
  state->settled_until = state->end = 1;

  RelayDatagramStream *self = _create_datagram_stream(&state->info);
  self->first_number = MAX(first->first_number, 1);
  self->state = state;
  self->checkpoint = state->end;
  self->checkpoint_time = now;
  return self;
}

/* streams_lock must be held */
static void
_use_datagram_stream(RelayDatagramStream *self)
{
  if (self->users++ == 0)
    _table_set_active(&received_datagram_streams, &self->super);
}

RelayDatagramStream *
relay_datagram_stream_acquire(const RelaySequence *first, time_t now)
{
  g_mutex_lock(&streams_lock);
  RelayDatagramStream *self = g_hash_table_lookup(received_datagram_streams.streams, &first->stream_id);
  if (!self)
    {
      self = _create_new_datagram_stream(first, now);
      self->users = 1;
    }
  else
    {
      /* a single datagram is not enough to replace another one in the persist file */
      if (self->users == 0 && !self->handle && self->is_checked && !self->successor_id)
        _save_datagram_stream(self);
      _use_datagram_stream(self);
    }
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

void
relay_datagram_stream_set_peer(RelayDatagramStream *self, const gchar *receiver, const gchar *peer_address)
{
  _lock_datagram_stream(self);
  if (self->state)
    {
      self->state->info.receiver = g_str_hash(receiver);
      g_strlcpy(self->state->info.peer_address, peer_address, sizeof(self->state->info.peer_address));
    }
  _unlock_datagram_stream(self);
}

void
relay_datagram_stream_set_last_received(RelayDatagramStream *self, time_t last_received)
{
  _lock_datagram_stream(self);
  if (self->state)
    self->state->info.last_received = last_received;
  _unlock_datagram_stream(self);
}

GArray *
relay_datagram_streams_get_peers(const gchar *receiver, time_t now)
{
  GArray *peers = g_array_new(FALSE, FALSE, sizeof(RelayDatagramPeer));

  g_mutex_lock(&streams_lock);
  for (gint i = 0; i < RELAY_DATAGRAM_MAX_SAVED_STREAMS; i++)
    {
      RelayDatagramStream *stream = datagram_entries.streams[i];
      if (!stream)
        continue;

      _lock_datagram_stream(stream);
      const DatagramStreamInfo *info = &stream->state->info;
      RelayDatagramPeer peer = { .stream_id = info->id, .last_received = info->last_received };
      if (info->receiver == g_str_hash(receiver) && info->last_received != 0 &&
          now - peer.last_received <= RELAY_DATAGRAM_MAX_SILENCE)
        {
          g_strlcpy(peer.address, info->peer_address, sizeof(peer.address));
          g_array_append_val(peers, peer);
        }
      _unlock_datagram_stream(stream);
    }
  g_mutex_unlock(&streams_lock);
  return peers;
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
_add_neighbours(RelayLoss *self, const DatagramStreamState *state)
{
  if (state->last.number < self->first)
    self->previous = state->last;
  else if (state->before_gap.number < self->first)
    self->previous = state->before_gap;

  if (state->after_gap.number > self->last)
    self->next = state->after_gap;
}

/* To be called before anything is settled because of this message, so that it
 * can be reported as the one after the lost ones. */
static inline void
_track_gaps(DatagramStreamState *state, guint64 number, const RelayUniqid *uniqid)
{
  if (number <= state->last.number)
    return;

  RelayMessage message = { .number = number, .uniqid = *uniqid };
  if (number != state->last.number + 1)
    {
      if (state->gap_start < state->settled_until)
        {
          state->gap_start = state->last.number + 1;
          state->before_gap = state->last;
        }
      state->after_gap = message;
    }
  state->last = message;
}

/* @before_usec belongs to a message that is not older than the ones before @until */
static void
_settle_datagrams(RelayDatagramStream *self, guint64 until, guint64 before_usec, RelayLoss *loss)
{
  DatagramStreamState *state = self->state;
  guint64 *settled_until = &state->settled_until;
  RelayLoss lost = { .after_usec = state->settled_usec, .before_usec = before_usec };

  while (*settled_until < MIN(until, state->end))
    {
      guint64 *word = &state->received[*settled_until / 64 % G_N_ELEMENTS(state->received)];
      guint first_bit = *settled_until % 64;
      guint count = MIN(64 - first_bit, MIN(until, state->end) - *settled_until);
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
      _add_neighbours(&lost, state);
      _merge_loss(loss, &lost);
    }
  if (*settled_until >= self->checkpoint)
    state->settled_usec = self->checkpoint_usec;
}

/* @number is not settled yet.  Without @uniqid it was not received, but it is the next one. */
static void
_register_datagram(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec, RelayLoss *loss)
{
  DatagramStreamState *state = self->state;
  guint64 end = number;

  if (uniqid)
    _track_gaps(state, number, uniqid);

  /* make room for an entire word, so that this is not needed for each message */
  if (number - state->settled_until >= RELAY_DATAGRAM_WINDOW)
    _settle_datagrams(self, ((number - RELAY_DATAGRAM_WINDOW) / 64 + 1) * 64, usec, loss);

  if (uniqid)
    {
      state->received[number / 64 % G_N_ELEMENTS(state->received)] |= G_GUINT64_CONSTANT(1) << (number % 64);
      end++;
    }
  if (end >= state->end)
    {
      state->end = end;
      state->end_usec = usec;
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

static guint64
_get_end(RelayDatagramStream *self)
{
  _lock_datagram_stream(self);
  guint64 end = self->state->end;
  _unlock_datagram_stream(self);
  return end;
}

/* Find the stream that @self continues, NULL if none.  @is_known is set if we
 * have ever received something with this numbering. */
static RelayDatagramStream *
_find_previous_stream(RelayDatagramStream *self, gboolean *is_known)
{
  RelayDatagramStream *previous = g_hash_table_lookup(received_datagram_streams.streams, &self->previous_id);
  RelayDatagramStream *stream;
  GHashTableIter iter;
  guint64 previous_end = 0;

  *is_known = FALSE;
  if (self->previous_id == 0)
    return NULL;

  if (previous && previous->is_checked)
    {
      *is_known = TRUE;
      return !previous->successor_id && _get_end(previous) <= self->first_number ? previous : NULL;
    }

  /* everything was lost from the previous one, so continue an earlier one */
  g_hash_table_iter_init(&iter, received_datagram_streams.streams);
  while (g_hash_table_iter_next(&iter, NULL, (gpointer *) &stream))
    {
      if (stream == self || !stream->is_checked || stream->original_id != self->original_id)
        continue;

      *is_known = TRUE;
      /* two streams that continue the same one don't continue each other */
      if (stream->successor_id || stream->previous_id == self->previous_id)
        continue;

      guint64 end = _get_end(stream);
      if (end <= self->first_number && end > previous_end)
        {
          previous = stream;
          previous_end = end;
        }
    }
  return previous_end ? previous : NULL;
}

/* The message that was received from the previous stream but nothing has
 * confirmed it, 0 if none.  The new stream does that. */
static guint64
_get_unconfirmed_number(RelayDatagramStream *self, RelayUniqid *uniqid, guint64 *usec)
{
  RelayDatagramStream *previous = g_hash_table_lookup(received_datagram_streams.streams, &self->previous_id);
  if (!previous)
    return 0;

  gboolean is_checked = previous->is_checked;
  if (is_checked)
    g_mutex_lock(&previous->lock);
  guint64 number = previous->is_jump_received && previous->jump < self->first_number ? previous->jump : 0;
  *uniqid = previous->jump_uniqid;
  *usec = previous->jump_usec;
  if (is_checked)
    g_mutex_unlock(&previous->lock);
  return number;
}

/* The messages missing from the end of the previous stream are reported as if
 * they were missing from this one.  The entry of the previous stream is reused
 * too, along with its mapping. */
static void
_take_over_stream(RelayDatagramStream *self, RelayDatagramStream *previous)
{
  _lock_datagram_stream(previous);
  previous->state->info = self->state->info;
  g_free(self->state);
  self->state = previous->state;
  self->handle = previous->handle;
  self->checkpoint = previous->checkpoint;
  self->checkpoint_usec = previous->checkpoint_usec;
  self->checkpoint_time = previous->checkpoint_time;
  for (gint i = 0; i < RELAY_DATAGRAM_MAX_SAVED_STREAMS && self->handle; i++)
    {
      if (datagram_entries.streams[i] == previous)
        datagram_entries.streams[i] = self;
    }
  previous->state = NULL;
  previous->handle = 0;
  previous->successor_id = self->super.id;
  _unlock_datagram_stream(previous);
}

static inline void
_register_unless_late(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec,
                      RelayLoss *loss)
{
  if (number >= self->state->settled_until)
    _register_datagram(self, number, uniqid, usec, loss);
}

static void
_start_from(RelayDatagramStream *self, guint64 first_number)
{
  self->state->settled_until = self->state->end = self->checkpoint = first_number;
  _save_datagram_stream(self);
  if (self->handle)
    self->state = persist_state_map_entry(datagram_entries.persist_state, self->handle);
}

/* We have received two datagrams from a new stream, @number and @usec belong to
 * the one with the lower number.  Find out where to start checking from. */
static void
_start_checking(RelayDatagramStream *self, guint64 number, guint64 usec, RelayLoss *loss)
{
  gboolean is_known;
  RelayUniqid unconfirmed_uniqid;
  guint64 unconfirmed_usec;

  g_mutex_lock(&streams_lock);
  guint64 unconfirmed_number = _get_unconfirmed_number(self, &unconfirmed_uniqid, &unconfirmed_usec);
  RelayDatagramStream *previous = _find_previous_stream(self, &is_known);
  if (previous)
    _take_over_stream(self, previous);
  else
    _start_from(self, is_known ? self->first_number : 1);
  self->is_checked = TRUE;
  g_mutex_unlock(&streams_lock);

  /* nothing is missing before this one, so it has arrived after the beginning */
  if (self->state->end_usec == 0 && number == self->state->end)
    self->checkpoint_usec = self->state->settled_usec = usec;
  if (unconfirmed_number)
    _register_unless_late(self, unconfirmed_number, &unconfirmed_uniqid, unconfirmed_usec, loss);

  if (is_known && !previous)
    msg_notice("The numbering of messages received from another syslog-ng on transport(relay-udp) went back, "
               "an old persist file may have been restored or copied there. Lost messages are detected from here, "
               "but the ones lost right before this remain unnoticed",
               evt_tag_str("peer_address", self->state->info.peer_address),
               evt_tag_printf("host_id", "%08x", (guint32) (self->super.id >> 32)),
               evt_tag_printf("connection_id", "%08x", (guint32) self->super.id),
               evt_tag_printf("first", "%" G_GUINT64_FORMAT, self->first_number));
}

/* A number that is not trusted on its own: a wrong one would make us take a lot
 * of messages as lost. */
static void
_handle_jump(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec, RelayLoss *loss)
{
  if (!_is_jump_confirmed(self, number, uniqid != NULL))
    {
      gboolean is_checked = self->is_checked;

      if (!is_checked)
        g_mutex_lock(&streams_lock);
      self->jump = number;
      self->jump_usec = usec;
      self->is_jump_received = uniqid != NULL;
      if (uniqid)
        self->jump_uniqid = *uniqid;
      if (!is_checked)
        g_mutex_unlock(&streams_lock);
      return;
    }

  if (!self->is_checked)
    _start_checking(self, MIN(number, self->jump), number < self->jump ? usec : self->jump_usec, loss);

  /* the lower one comes first, as everything too far behind it gets settled */
  if (number < self->jump)
    _register_unless_late(self, number, uniqid, usec, loss);
  _register_unless_late(self, self->jump, self->is_jump_received ? &self->jump_uniqid : NULL, self->jump_usec, loss);
  if (number >= self->jump)
    _register_unless_late(self, number, uniqid, usec, loss);
  self->jump = 0;
}

static void _receive_datagram(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec,
                              RelayLoss *loss);

/* the last ones of the previous stream may arrive after the first ones of the
 * next one, e.g. on another socket */
static void
_forward_to_successor(guint64 successor_id, guint64 number, const RelayUniqid *uniqid, guint64 usec, RelayLoss *loss)
{
  g_mutex_lock(&streams_lock);
  RelayDatagramStream *successor = g_hash_table_lookup(received_datagram_streams.streams, &successor_id);
  if (successor)
    _use_datagram_stream(successor);
  g_mutex_unlock(&streams_lock);

  if (!successor)
    return;
  _receive_datagram(successor, number, uniqid, usec, loss);
  relay_datagram_stream_release(successor);
}

/* @uniqid is NULL for a heartbeat */
static void
_receive_datagram(RelayDatagramStream *self, guint64 number, const RelayUniqid *uniqid, guint64 usec, RelayLoss *loss)
{
  _lock_datagram_stream(self);
  guint64 successor_id = self->successor_id;

  if (G_LIKELY(successor_id == 0))
    {
      if (G_UNLIKELY(!self->is_checked || _is_too_far_ahead(self->state->end, number)))
        _handle_jump(self, number, uniqid, usec, loss);
      else
        _register_unless_late(self, number, uniqid, usec, loss);
    }
  _unlock_datagram_stream(self);

  if (G_UNLIKELY(successor_id != 0))
    _forward_to_successor(successor_id, number, uniqid, usec, loss);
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
  gboolean is_unsettled = FALSE;

  _lock_datagram_stream(self);
  if (self->state)
    {
      /* the clock may have been set back too */
      if (now < self->checkpoint_time || now - self->checkpoint_time >= RELAY_DATAGRAM_MAX_DELAY)
        {
          _settle_datagrams(self, self->checkpoint, self->checkpoint_usec, loss);
          self->checkpoint = self->state->end;
          self->checkpoint_usec = self->state->end_usec;
          self->checkpoint_time = now;
        }
      is_unsettled = self->state->settled_until < self->state->end;
    }
  _unlock_datagram_stream(self);

  return is_unsettled;
}

void
relay_stream_global_init(void)
{
  sent_streams = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  saved_streams = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  _table_init(&received_streams, _free_stream);
  _table_init(&received_datagram_streams, _free_datagram_stream);
  last_connection_id = g_random_int();
}

void
relay_stream_global_deinit(void)
{
  g_clear_pointer(&sent_streams, g_hash_table_unref);
  g_clear_pointer(&saved_streams, g_hash_table_unref);
  _table_deinit(&received_streams);
  _table_deinit(&received_datagram_streams);
  datagram_entries.persist_state = NULL;
}
