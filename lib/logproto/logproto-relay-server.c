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
#include "logproto-relay-server.h"
#include "logproto-framed-server.h"
#include "relay-header.h"
#include "relay-stream.h"
#include "messages.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"

typedef struct _LogProtoRelayServer
{
  LogProtoFramedServer super;

  /* parsed from the header of the current message, kept here until the
   * message itself is received */
  LogTransportAuxData message_aux;
  RelaySequence message_sequence;

  RelayAddressCache address_cache;

  /* the messages received so far, NULL if they are not numbered */
  RelayStreamRun *run;
  RelaySequence expected;

  struct
  {
    StatsCounterItem *lost_events;
  } metrics;
} LogProtoRelayServer;

static gboolean
_extract_relay_header(LogProtoFramedServer *s, gboolean *need_more_data)
{
  LogProtoRelayServer *self = (LogProtoRelayServer *) s;
  gsize header_len;

  switch (relay_header_parse(&s->buffer[s->buffer_pos], s->buffer_end - s->buffer_pos,
                             &self->address_cache, &self->message_aux, &self->message_sequence,
                             &header_len, &s->frame_len))
    {
    case RHPR_SUCCESS:
      s->buffer_pos += header_len;
      *need_more_data = FALSE;
      return TRUE;

    case RHPR_NEED_MORE_DATA:
      *need_more_data = TRUE;
      return TRUE;

    case RHPR_HEARTBEAT:
    case RHPR_INVALID:
    default:
      log_proto_framed_server_handle_invalid_frame_header(s, s->buffer_pos);
      return FALSE;
    }
}

/* The header replaces everything we know about the connection, even if some of
 * it is missing: the TLS identity of the relay for instance must not be
 * attributed to an original client that did not use TLS.
 *
 * The exception is the source address: LogReader falls back to the address of
 * the connection without one.  Such messages were not received over IP but
 * originate from the host of the relay (e.g. unix domain sockets or files),
 * so the address of the relay is the right one. */
static void
_get_relayed_aux(LogProtoFramedServer *s, LogTransportAuxData *aux)
{
  LogProtoRelayServer *self = (LogProtoRelayServer *) s;

  log_transport_aux_data_move(aux, &self->message_aux);
}

static void
_end_run(LogProtoRelayServer *self)
{
  if (!self->run)
    return;

  stats_counter_add(self->metrics.lost_events, relay_stream_end_run(self->run, self->expected.number));
  self->run = NULL;
}

static void
_start_run(LogProtoRelayServer *self)
{
  const RelaySequence *first = &self->message_sequence;

  self->expected = *first;
  stats_counter_add(self->metrics.lost_events, relay_stream_start_run(first, &self->run));
}

/* Must only be called once the message is complete: the sender repeats a
 * message that it could only send in part. */
static inline void
_track_sequence(LogProtoRelayServer *self)
{
  const RelaySequence *sequence = &self->message_sequence;

  if (sequence->stream_id == 0)
    return;

  if (G_UNLIKELY(sequence->stream_id != self->expected.stream_id || sequence->number != self->expected.number))
    {
      _end_run(self);
      _start_run(self);
    }
  self->expected.number++;
}

static LogProtoStatus
log_proto_relay_server_fetch(LogProtoServer *s, const guchar **msg, gsize *msg_len, gboolean *may_read,
                             LogTransportAuxData *aux, Bookmark *bookmark)
{
  if (!log_transport_stack_start_tls_if_configured(&s->transport_stack))
    {
      msg_error("Error switching the connection to TLS",
                evt_tag_int(EVT_TAG_FD, s->transport_stack.fd));
      return LPS_ERROR;
    }

  LogProtoStatus status = log_proto_framed_server_fetch_method(s, msg, msg_len, may_read, aux, bookmark);
  if (status == LPS_SUCCESS && *msg)
    _track_sequence((LogProtoRelayServer *) s);
  return status;
}

static gboolean
log_proto_relay_server_validate_options(LogProtoServer *s)
{
  if (s->options->init_buffer_size < RELAY_HEADER_MAX_LEN)
    {
      msg_error("log-msg-size() is too small for transport(relay), the header of the messages may not fit",
                evt_tag_long("log_msg_size", s->options->init_buffer_size),
                evt_tag_int("min_log_msg_size", RELAY_HEADER_MAX_LEN));
      return FALSE;
    }
  return log_proto_server_validate_options_method(s);
}

static void
_register_stats(LogProtoRelayServer *self, StatsClusterKeyBuilder *kb)
{
  if (!kb)
    return;

  stats_cluster_key_builder_push(kb);
  stats_cluster_key_builder_set_name(kb, METRIC(input_lost_events_total));
  StatsClusterKey *key = stats_cluster_key_builder_build_single(kb);
  stats_cluster_key_builder_pop(kb);

  stats_lock();
  stats_register_counter(STATS_LEVEL0, key, SC_TYPE_SINGLE_VALUE, &self->metrics.lost_events);
  stats_unlock();

  stats_cluster_key_free(key);
}

static void
_unregister_stats(LogProtoRelayServer *self)
{
  stats_lock();
  stats_unregister_counter(&self->metrics.lost_events);
  stats_unlock();
}

static void
log_proto_relay_server_free(LogProtoServer *s)
{
  LogProtoRelayServer *self = (LogProtoRelayServer *) s;

  _end_run(self);
  _unregister_stats(self);
  log_transport_aux_data_destroy(&self->message_aux);
  relay_address_cache_clear(&self->address_cache);
  log_proto_framed_server_free_method(s);
}

LogProtoServer *
log_proto_relay_server_new(LogTransport *transport, const LogProtoServerOptions *options,
                           StatsClusterKeyBuilder *kb)
{
  LogProtoRelayServer *self = g_new0(LogProtoRelayServer, 1);

  log_proto_framed_server_init(&self->super, transport, options, kb);
  self->super.extract_frame_header = _extract_relay_header;
  self->super.max_frame_header_len = RELAY_HEADER_MAX_LEN;
  self->super.get_message_aux = _get_relayed_aux;
  self->super.super.fetch = log_proto_relay_server_fetch;
  self->super.super.validate_options = log_proto_relay_server_validate_options;
  self->super.super.free_fn = log_proto_relay_server_free;
  _register_stats(self, kb);

  return &self->super.super;
}
