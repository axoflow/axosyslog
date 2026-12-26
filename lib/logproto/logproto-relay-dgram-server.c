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
#include "logproto-relay-dgram-server.h"
#include "logproto-buffered-server.h"
#include "relay-header.h"
#include "relay-stream.h"
#include "logmsg/logmsg.h"
#include "messages.h"
#include "str-format.h"
#include "timeutils/cache.h"
#include "timeutils/format.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"

#include <string.h>

/* Where a stream may be stored in the cache: in one of a few consecutive slots,
 * starting from the one selected by its hash.  This makes it unlikely that
 * two active streams keep replacing each other, unless there are more than
 * a hundred of them. */
#define SENDER_CACHE_BITS 8
#define SENDER_CACHE_SIZE (1 << SENDER_CACHE_BITS)
#define SENDER_CACHE_PROBES 8

/* how often to log the messages lost from the same relay, in seconds */
#define LOSS_REPORT_INTERVAL 5

/* what we know about the relay that sends a stream, so that it doesn't have to
 * be looked up or formatted for each datagram */
typedef struct _RelaySender
{
  /* 0 if the messages are not numbered, there's no stream in that case */
  guint64 stream_id;
  RelayDatagramStream *stream;
  time_t last_used;

  GSockAddr *addr;
  gsize ip_len;
  gsize port_len;
  gchar ip[MAX_SOCKADDR_STRING];
  gchar port[8];

  /* not reported yet */
  RelayLoss loss;
  guint64 counted_loss;
  time_t last_report;

  StatsCounterItem *lost_events;

  /* Heartbeats included.  Nothing can be received if the network is down, so it
   * takes something independent from us to raise an alert based on this. */
  StatsCounterItem *last_received;
  time_t last_received_exported;
} RelaySender;

typedef struct _LogProtoRelayDGramServer
{
  LogProtoBufferedServer super;

  /* parsed from the header of the current datagram */
  LogTransportAuxData message_aux;
  RelayAddressCache address_cache;

  /* A socket receives the messages of all relays mixed together.  Unused slots
   * are zeroed. */
  RelaySender *senders;
  time_t last_expiry;

  /* identifies this source after a restart */
  gchar *persist_name;

  /* there may be missing messages or a loss that is not reported yet */
  gboolean is_expiry_needed;
  LogProtoPrepareAction (*poll_prepare_without_expiry)(LogProtoServer *s, GIOCondition *cond, gint *timeout);

  gboolean invalid_datagram_reported;
  StatsClusterKeyBuilder *kb;
  struct
  {
    StatsCounterItem *invalid_frame_header;
  } metrics;
} LogProtoRelayDGramServer;

static void
_register_counter(LogProtoRelayDGramServer *self, RelaySender *sender, const gchar *name, StatsCounterItem **counter)
{
  /* the driver only has this label for connections */
  stats_cluster_key_builder_push(self->kb);
  stats_cluster_key_builder_set_name(self->kb, name);
  stats_cluster_key_builder_add_label(self->kb, stats_cluster_label("peer_address", sender->ip));
  StatsClusterKey *key = stats_cluster_key_builder_build_single(self->kb);
  stats_cluster_key_builder_pop(self->kb);

  /* dynamic, as it depends on the incoming traffic how many there are */
  stats_lock();
  stats_unregister_counter(counter);
  stats_register_dynamic_counter(STATS_LEVEL0, key, SC_TYPE_SINGLE_VALUE, counter);
  stats_unlock();

  stats_cluster_key_free(key);
}

static void
_register_counters(LogProtoRelayDGramServer *self, RelaySender *sender)
{
  if (!self->kb)
    return;

  _register_counter(self, sender, METRIC(input_lost_events_total), &sender->lost_events);
  _register_counter(self, sender, METRIC(input_last_received_timestamp_seconds), &sender->last_received);
  sender->last_received_exported = 0;
}

static const gchar *
_format_usec(guint64 usec, GString *buf)
{
  UnixTime stamp =
  {
    .ut_sec = usec / G_USEC_PER_SEC,
    .ut_usec = usec % G_USEC_PER_SEC,
    .ut_gmtoff = 0,
  };

  if (usec == 0)
    return "unknown";
  format_unix_time(&stamp, buf, TS_FMT_ISO, 0, 6);
  return buf->str;
}

static const gchar *
_format_uniqid(const RelayUniqid *uniqid, GString *buf)
{
  /* the sender doesn't have use-uniqid() enabled or there was no such message */
  if (uniqid->rcptid == 0)
    return "unknown";
  g_string_printf(buf, "%08x@%016" G_GINT64_MODIFIER "x", uniqid->host_id, uniqid->rcptid);
  return buf->str;
}

/* This is what it takes to send the messages again: which host has them and
 * where to look for them. */
static void
_report_loss(RelaySender *sender)
{
  GString *after = g_string_new("");
  GString *before = g_string_new("");
  GString *previous = g_string_new("");
  GString *next = g_string_new("");

  msg_notice("Messages of another syslog-ng were lost on their way to transport(relay-udp)",
             evt_tag_str("peer_address", sender->ip),
             evt_tag_printf("host_id", "%08x", (guint32) (sender->stream_id >> 32)),
             evt_tag_printf("connection_id", "%08x", (guint32) sender->stream_id),
             evt_tag_printf("lost", "%" G_GUINT64_FORMAT, sender->loss.count),
             evt_tag_printf("first", "%" G_GUINT64_FORMAT, sender->loss.first),
             evt_tag_printf("last", "%" G_GUINT64_FORMAT, sender->loss.last),
             evt_tag_str("received_after", _format_usec(sender->loss.after_usec, after)),
             evt_tag_str("received_before", _format_usec(sender->loss.before_usec, before)),
             evt_tag_str("previous_uniqid", _format_uniqid(&sender->loss.previous.uniqid, previous)),
             evt_tag_str("next_uniqid", _format_uniqid(&sender->loss.next.uniqid, next)));

  g_string_free(after, TRUE);
  g_string_free(before, TRUE);
  g_string_free(previous, TRUE);
  g_string_free(next, TRUE);
}

static void
_process_loss(RelaySender *sender, time_t now, gboolean force_report)
{
  if (sender->loss.count == 0)
    return;

  stats_counter_add(sender->lost_events, sender->loss.count - sender->counted_loss);
  sender->counted_loss = sender->loss.count;

  /* messages may be lost all the time, don't fill the logs with that */
  if (!force_report && now >= sender->last_report && now - sender->last_report < LOSS_REPORT_INTERVAL)
    return;

  _report_loss(sender);
  memset(&sender->loss, 0, sizeof(sender->loss));
  sender->counted_loss = 0;
  sender->last_report = now;
}

static void
_clear_sender(RelaySender *sender)
{
  if (sender->stream)
    {
      _process_loss(sender, 0, TRUE);
      relay_datagram_stream_release(sender->stream);
    }
  g_sockaddr_unref(sender->addr);

  if (sender->lost_events || sender->last_received)
    {
      stats_lock();
      stats_unregister_counter(&sender->lost_events);
      stats_unregister_counter(&sender->last_received);
      stats_unlock();
    }
  memset(sender, 0, sizeof(*sender));
}

static RelaySender *
_get_sender(LogProtoRelayDGramServer *self, const RelaySequence *sequence, time_t now)
{
  guint first_slot = (sequence->stream_id * G_GUINT64_CONSTANT(0x9E3779B97F4A7C15)) >> (64 - SENDER_CACHE_BITS);
  RelaySender *oldest = NULL;

  for (guint i = 0; i < SENDER_CACHE_PROBES; i++)
    {
      RelaySender *sender = &self->senders[(first_slot + i) % SENDER_CACHE_SIZE];

      if (G_LIKELY(sender->stream_id == sequence->stream_id))
        {
          sender->last_used = now;
          return sender;
        }
      if (!oldest || sender->last_used < oldest->last_used)
        oldest = sender;
    }

  _clear_sender(oldest);
  oldest->stream_id = sequence->stream_id;
  oldest->last_used = now;
  if (sequence->stream_id != 0)
    oldest->stream = relay_datagram_stream_acquire(sequence, now);
  return oldest;
}

static inline gboolean
_is_same_sockaddr(const GSockAddr *a, const GSockAddr *b)
{
  return a->super.salen == b->super.salen && memcmp(&a->sa, &b->sa, a->super.salen) == 0;
}

static void
_update_sender_address(LogProtoRelayDGramServer *self, RelaySender *sender, GSockAddr *addr)
{
  gchar ip[MAX_SOCKADDR_STRING];

  g_sockaddr_unref(sender->addr);
  sender->addr = g_sockaddr_ref(addr);

  g_sockaddr_format(addr, ip, sizeof(ip), GSA_ADDRESS_ONLY);
  gboolean is_ip_changed = strcmp(sender->ip, ip) != 0;
  g_strlcpy(sender->ip, ip, sizeof(sender->ip));
  sender->ip_len = strlen(sender->ip);
  sender->port_len = format_uint64_into_padded_buffer(sender->port, sizeof(sender->port), 0, ' ', 10,
                                                      g_sockaddr_get_port(addr));

  if (!sender->stream)
    return;
  if (is_ip_changed)
    _register_counters(self, sender);
  if (self->persist_name)
    relay_datagram_stream_set_peer(sender->stream, self->persist_name, sender->ip);
}

/* There's no connection that LogReader could take the address of the relay
 * from, so it has to be added to each message. */
static void
_set_relay_address(LogProtoRelayDGramServer *self, RelaySender *sender, LogTransportAuxData *datagram_aux)
{
  LogTransportAuxData *aux = &self->message_aux;

  if (!datagram_aux->peer_addr)
    return;

  log_transport_aux_data_add_nv_pair(aux, LM_V_PEER_IP, sender->ip, sender->ip_len);
  log_transport_aux_data_add_nv_pair(aux, LM_V_PEER_PORT, sender->port, sender->port_len);

  /* not received over IP but originates from the host of the relay */
  if (!aux->peer_addr)
    {
      log_transport_aux_data_set_peer_addr_ref(aux, g_sockaddr_ref(datagram_aux->peer_addr));
      log_transport_aux_data_set_local_addr_ref(aux, g_sockaddr_ref(datagram_aux->local_addr));
    }
}

static void
_expire_missing_messages(LogProtoRelayDGramServer *self, time_t now)
{
  self->is_expiry_needed = FALSE;
  for (gint i = 0; i < SENDER_CACHE_SIZE; i++)
    {
      RelaySender *sender = &self->senders[i];

      if (!sender->stream)
        continue;
      if (relay_datagram_stream_expire(sender->stream, now, &sender->loss))
        self->is_expiry_needed = TRUE;
      _process_loss(sender, now, FALSE);
      if (sender->loss.count > 0)
        self->is_expiry_needed = TRUE;
    }
  self->last_expiry = now;
}

/* the last messages of a relay may be followed by nothing for a long time */
static LogProtoPrepareAction
log_proto_relay_dgram_server_poll_prepare(LogProtoServer *s, GIOCondition *cond, gint *timeout)
{
  LogProtoRelayDGramServer *self = (LogProtoRelayDGramServer *) s;

  if (self->is_expiry_needed)
    *timeout = RELAY_DATAGRAM_MAX_DELAY;
  return self->poll_prepare_without_expiry(s, cond, timeout);
}

static gboolean
log_proto_relay_dgram_server_handle_timeout(LogProtoServer *s)
{
  LogProtoRelayDGramServer *self = (LogProtoRelayDGramServer *) s;

  if (!self->is_expiry_needed)
    return FALSE;

  _expire_missing_messages(self, get_cached_realtime_sec());
  return TRUE;
}

static void
_handle_invalid_datagram(LogProtoRelayDGramServer *self, const guchar *datagram, gsize datagram_len)
{
  GSockAddr *peer_addr = self->super.buffer_aux.peer_addr;
  gchar peer[MAX_SOCKADDR_STRING] = "unknown";

  stats_counter_inc(self->metrics.invalid_frame_header);

  /* anyone can send us such datagrams, don't let them fill the logs */
  if (self->invalid_datagram_reported)
    return;
  self->invalid_datagram_reported = TRUE;

  if (peer_addr)
    g_sockaddr_format(peer_addr, peer, sizeof(peer), GSA_FULL);
  msg_error("Dropping a datagram without a valid header, transport(relay-udp) only accepts messages from "
            "the same transport of another syslog-ng. This is only reported once, "
            "see the input_transport_errors_total metric for the number of such datagrams",
            evt_tag_mem("header", datagram, MIN(datagram_len, 16)),
            evt_tag_str("peer_addr", peer),
            evt_tag_int(EVT_TAG_FD, self->super.super.transport_stack.fd));
}

static inline guint64
_get_aux_usec(const LogTransportAuxData *aux)
{
  return (guint64) aux->timestamp.tv_sec * G_USEC_PER_SEC + aux->timestamp.tv_nsec / 1000;
}

static RelaySender *
_update_sender(LogProtoRelayDGramServer *self, const RelaySequence *sequence, time_t now)
{
  RelaySender *sender = _get_sender(self, sequence, now);
  GSockAddr *addr = self->super.buffer_aux.peer_addr;

  if (addr && G_UNLIKELY(!sender->addr || !_is_same_sockaddr(sender->addr, addr)))
    _update_sender_address(self, sender, addr);

  if (sender->last_received_exported != now)
    {
      stats_counter_set(sender->last_received, now);
      sender->last_received_exported = now;
      if (sender->stream)
        relay_datagram_stream_set_last_received(sender->stream, now);
    }
  return sender;
}

static gboolean
log_proto_relay_dgram_server_fetch_from_buffer(LogProtoBufferedServer *s, const guchar *buffer_start,
                                               gsize buffer_bytes, const guchar **msg, gsize *msg_len)
{
  LogProtoRelayDGramServer *self = (LogProtoRelayDGramServer *) s;
  LogProtoBufferedServerState *state = log_proto_buffered_server_get_state(s);
  RelaySequence sequence;
  gsize header_len;
  guint32 message_len;

  /* the buffer contains a single datagram */
  state->pending_buffer_pos = state->pending_buffer_end;
  log_proto_buffered_server_put_state(s);

  /* success without a message: return to the main loop before the next one */
  *msg = NULL;
  *msg_len = 0;

  RelayHeaderParseResult result = relay_header_parse(buffer_start, buffer_bytes, &self->address_cache,
                                                     &self->message_aux, &sequence, &header_len, &message_len);
  gboolean is_message = result == RHPR_SUCCESS && message_len >= buffer_bytes - header_len;
  if (!is_message && (result != RHPR_HEARTBEAT || sequence.stream_id == 0))
    {
      _handle_invalid_datagram(self, buffer_start, buffer_bytes);
      return TRUE;
    }

  time_t now = get_cached_realtime_sec();
  guint64 usec = _get_aux_usec(&self->message_aux);
  RelaySender *sender = _update_sender(self, &sequence, now);

  if (!is_message)
    relay_datagram_stream_receive_heartbeat(sender->stream, sequence.number, usec, &sender->loss);
  else if (sender->stream)
    {
      const RelayUniqid uniqid = { .rcptid = self->message_aux.rcptid, .host_id = self->message_aux.host_id };
      relay_datagram_stream_receive(sender->stream, sequence.number, &uniqid, usec, &sender->loss);
    }
  self->is_expiry_needed = TRUE;
  if (G_UNLIKELY(now != self->last_expiry))
    _expire_missing_messages(self, now);

  if (!is_message)
    return TRUE;

  *msg = buffer_start + header_len;
  /* it was truncated if longer than the buffer, just like with transport(udp) */
  *msg_len = MIN(message_len, buffer_bytes - header_len);

  _set_relay_address(self, sender, &s->buffer_aux);
  log_transport_aux_data_move(&s->buffer_aux, &self->message_aux);
  return TRUE;
}

/* Continue with the relays that we received something from before the restart.
 * If the network is down, then nothing else would tell about them, not even
 * the lack of a metric. */
static void
_restore_senders(LogProtoRelayDGramServer *self)
{
  GArray *peers = relay_datagram_streams_get_peers(self->persist_name, get_cached_realtime_sec());

  for (guint i = 0; i < peers->len; i++)
    {
      const RelayDatagramPeer *peer = &g_array_index(peers, RelayDatagramPeer, i);
      const RelaySequence sequence = { .stream_id = peer->stream_id };
      RelaySender *sender = _get_sender(self, &sequence, peer->last_received);

      g_strlcpy(sender->ip, peer->address, sizeof(sender->ip));
      _register_counters(self, sender);
      /* a relay may have several streams */
      if ((time_t) stats_counter_get(sender->last_received) < peer->last_received)
        stats_counter_set(sender->last_received, peer->last_received);

      /* there may have been missing messages when we stopped */
      self->is_expiry_needed = TRUE;
    }
  g_array_free(peers, TRUE);
}

/* a stream may arrive on any of the sockets, so its state does not belong to
 * the driver */
static gboolean
log_proto_relay_dgram_server_restart_with_state(LogProtoServer *s, PersistState *state, const gchar *persist_name)
{
  LogProtoRelayDGramServer *self = (LogProtoRelayDGramServer *) s;

  if (!relay_datagram_streams_restart_with_state(state))
    return FALSE;

  g_free(self->persist_name);
  self->persist_name = g_strdup(persist_name);
  _restore_senders(self);
  return TRUE;
}

static gboolean
log_proto_relay_dgram_server_validate_options(LogProtoServer *s)
{
  if (s->options->encoding)
    {
      /* would be applied to the header too */
      msg_error("encoding() is not supported by transport(relay-udp), use it on the relay instead",
                evt_tag_str("encoding", s->options->encoding));
      return FALSE;
    }
  return log_proto_buffered_server_validate_options_method(s);
}

static void
_register_stats(LogProtoRelayDGramServer *self, StatsClusterKeyBuilder *kb)
{
  if (!kb)
    return;

  self->kb = stats_cluster_key_builder_clone(kb);

  stats_cluster_key_builder_push(kb);
  stats_cluster_key_builder_set_name(kb, METRIC(input_transport_errors_total));
  stats_cluster_key_builder_add_label(kb, stats_cluster_label("reason", "invalid-frame-header"));
  StatsClusterKey *key = stats_cluster_key_builder_build_single(kb);
  stats_cluster_key_builder_pop(kb);

  stats_lock();
  stats_register_counter(STATS_LEVEL1, key, SC_TYPE_SINGLE_VALUE, &self->metrics.invalid_frame_header);
  stats_unlock();

  stats_cluster_key_free(key);
}

static void
_unregister_stats(LogProtoRelayDGramServer *self)
{
  if (!self->kb)
    return;

  stats_lock();
  stats_unregister_counter(&self->metrics.invalid_frame_header);
  stats_unlock();

  stats_cluster_key_builder_free(self->kb);
}

static void
log_proto_relay_dgram_server_free(LogProtoServer *s)
{
  LogProtoRelayDGramServer *self = (LogProtoRelayDGramServer *) s;

  for (gint i = 0; i < SENDER_CACHE_SIZE; i++)
    _clear_sender(&self->senders[i]);
  g_free(self->senders);
  g_free(self->persist_name);

  _unregister_stats(self);
  log_transport_aux_data_destroy(&self->message_aux);
  relay_address_cache_clear(&self->address_cache);
  log_proto_buffered_server_free_method(s);
}

/* log-msg-size() applies to the message, so leave room for the header too */
static void
_allocate_buffer(LogProtoBufferedServer *s)
{
  LogProtoBufferedServerState *state = log_proto_buffered_server_get_state(s);

  state->buffer_size = s->super.options->init_buffer_size + RELAY_HEADER_MAX_LEN;
  s->buffer = g_malloc(state->buffer_size);
  log_proto_buffered_server_put_state(s);
}

LogProtoServer *
log_proto_relay_dgram_server_new(LogTransport *transport, const LogProtoServerOptions *options,
                                 StatsClusterKeyBuilder *kb)
{
  LogProtoRelayDGramServer *self = g_new0(LogProtoRelayDGramServer, 1);

  log_proto_buffered_server_init(&self->super, transport, options);
  self->super.fetch_from_buffer = log_proto_relay_dgram_server_fetch_from_buffer;
  self->super.stream_based = FALSE;
  self->poll_prepare_without_expiry = self->super.super.poll_prepare;
  self->super.super.poll_prepare = log_proto_relay_dgram_server_poll_prepare;
  self->super.super.handle_timeout = log_proto_relay_dgram_server_handle_timeout;
  self->super.super.restart_with_state = log_proto_relay_dgram_server_restart_with_state;
  self->super.super.validate_options = log_proto_relay_dgram_server_validate_options;
  self->super.super.free_fn = log_proto_relay_dgram_server_free;

  self->senders = g_new0(RelaySender, SENDER_CACHE_SIZE);
  _allocate_buffer(&self->super);
  _register_stats(self, kb);

  return &self->super.super;
}
