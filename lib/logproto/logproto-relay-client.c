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
#include "logproto-relay-client.h"
#include "logproto-text-client.h"
#include "relay-header.h"
#include "relay-stream.h"
#include "gsocket.h"
#include "messages.h"

/* in seconds, sent if there was nothing else to send in the meantime */
#define HEARTBEAT_INTERVAL 5

typedef struct _LogProtoRelayClient
{
  LogProtoTextClient super;

  /* the destination and the server it is connected to, NULL if there's
   * nothing to identify the destination by */
  gchar *stream_name;

  RelaySequence next;

  /* relay-udp only, handle is the entry that the stream is saved to, 0 if none */
  PersistState *persist_state;
  PersistEntryHandle handle;
  guint64 next_to_write;
  LogProtoStatus (*flush_without_saving)(LogProtoClient *s);
  gboolean (*poll_prepare_without_heartbeat)(LogProtoClient *s, GIOCondition *cond, GIOCondition *idle_cond,
                                             gint *timeout);
} LogProtoRelayClient;

/* the messages that were not written completely will be sent again */
static RelaySequence
_get_next_to_write(LogProtoRelayClient *self)
{
  RelaySequence next = self->next;

  next.number -= self->super.batch.count - self->super.batch.acked;
  return next;
}

static void
_save_stream(LogProtoRelayClient *self, guint64 next_number)
{
  if (!self->handle)
    return;

  RelaySequence next = self->next;
  next.number = next_number;
  relay_stream_save(self->persist_state, self->handle, &next);
}

/* Not done before the first message, when the previous connection has already
 * released the stream for sure. */
static void
_acquire_stream(LogProtoRelayClient *self)
{
  if (self->next.stream_id != 0 || !self->stream_name)
    return;

  relay_stream_acquire(self->stream_name, &self->next);
  self->next_to_write = self->next.number;
  _save_stream(self, self->next_to_write);
}

static void
_release_stream(LogProtoRelayClient *self)
{
  if (self->next.stream_id == 0)
    return;

  RelaySequence next = _get_next_to_write(self);
  relay_stream_release(self->stream_name, &next);
}

static LogProtoStatus
log_proto_relay_client_post(LogProtoClient *s, LogMessage *logmsg, const guchar *msg, gsize msg_len,
                            gboolean *consumed)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;
  guchar header[RELAY_HEADER_MAX_LEN];

  *consumed = FALSE;
  if (!log_transport_stack_start_tls_if_configured(&s->transport_stack))
    {
      msg_error("Error switching the connection to TLS",
                evt_tag_int(EVT_TAG_FD, s->transport_stack.fd));
      return LPS_ERROR;
    }

  _acquire_stream(self);
  gsize header_len = relay_header_format(logmsg, msg_len, &self->next, header);
  LogProtoStatus status = log_proto_text_client_post_with_prefix(s, header, header_len, msg, msg_len, consumed);
  if (*consumed)
    self->next.number++;
  return status;
}

static gboolean
log_proto_relay_client_restart_with_state(LogProtoClient *s, PersistState *state, const gchar *persist_name)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;
  gchar peer[MAX_SOCKADDR_STRING];

  /* Each server has a stream of its own, otherwise a server would take the
   * messages sent to the others (e.g. because of a failover) as lost. */
  GSockAddr *peer_addr = g_socket_get_peer_name(s->transport_stack.fd);
  if (!peer_addr)
    return FALSE;

  g_free(self->stream_name);
  self->stream_name = g_strdup_printf("%s,%s", persist_name,
                                      g_sockaddr_format(peer_addr, peer, sizeof(peer), GSA_FULL));
  g_sockaddr_unref(peer_addr);
  return TRUE;
}

static void
log_proto_relay_client_free(LogProtoClient *s)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;

  _release_stream(self);
  g_free(self->stream_name);
  log_proto_text_client_free_method(s);
}

LogProtoClient *
log_proto_relay_client_new(LogTransport *transport, const LogProtoClientOptions *options)
{
  LogProtoRelayClient *self = g_new0(LogProtoRelayClient, 1);

  log_proto_text_client_init(&self->super, transport, options, TRUE);
  self->super.super.post = log_proto_relay_client_post;
  self->super.super.restart_with_state = log_proto_relay_client_restart_with_state;
  self->super.super.free_fn = log_proto_relay_client_free;

  return &self->super.super;
}

/* Saved before the messages are written: if we are killed right after that,
 * then their numbers must not be used again, as that would hide their loss.
 *
 * NOTE: next may not contain the message being posted yet */
static LogProtoStatus
log_proto_relay_dgram_client_flush(LogProtoClient *s)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;
  gint pending = self->super.batch.count - self->super.batch.acked;

  if (pending > 0)
    _save_stream(self, self->next_to_write + pending);

  LogProtoStatus status = self->flush_without_saving(s);
  gint remaining = self->super.batch.count - self->super.batch.acked;

  self->next_to_write += pending - remaining;
  if (remaining > 0)
    _save_stream(self, self->next_to_write);
  return status;
}

/* There's no other way to tell the receiver about the loss of the last
 * messages or that the network still works.
 *
 * NOTE: these keep the connection busy, so idle-timeout() never elapses. */
static gboolean
log_proto_relay_dgram_client_poll_prepare(LogProtoClient *s, GIOCondition *cond, GIOCondition *idle_cond,
                                          gint *timeout)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;

  *timeout = HEARTBEAT_INTERVAL;
  return self->poll_prepare_without_heartbeat(s, cond, idle_cond, timeout);
}

static void
_send_heartbeat(LogProtoRelayClient *self)
{
  LogTransportStack *transport_stack = &self->super.super.transport_stack;
  RelaySequence next = _get_next_to_write(self);
  guchar heartbeat[RELAY_HEADER_MAX_LEN];

  if (next.stream_id == 0)
    return;

  /* just like a message, it may be lost: the next one will do */
  gsize len = relay_header_format_heartbeat(&next, heartbeat);
  if (log_transport_stack_write(transport_stack, heartbeat, len) < 0)
    msg_debug("Error sending a heartbeat on transport(relay-udp)",
              evt_tag_int(EVT_TAG_FD, transport_stack->fd),
              evt_tag_error(EVT_TAG_OSERROR));
}

static gboolean
log_proto_relay_dgram_client_handle_timeout(LogProtoClient *s)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;

  _acquire_stream(self);
  _send_heartbeat(self);
  return TRUE;
}

static gboolean
log_proto_relay_dgram_client_restart_with_state(LogProtoClient *s, PersistState *state, const gchar *persist_name)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;

  if (!log_proto_relay_client_restart_with_state(s, state, persist_name))
    return FALSE;

  self->persist_state = state;
  self->handle = relay_stream_load(state, self->stream_name);
  return self->handle != 0;
}

static void
log_proto_relay_dgram_client_free(LogProtoClient *s)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;

  /* it may take a long time until we are started again */
  _send_heartbeat(self);
  log_proto_relay_client_free(s);
}

LogProtoClient *
log_proto_relay_dgram_client_new(LogTransport *transport, const LogProtoClientOptions *options)
{
  LogProtoClient *s = log_proto_relay_client_new(transport, options);
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;

  self->poll_prepare_without_heartbeat = s->poll_prepare;
  s->poll_prepare = log_proto_relay_dgram_client_poll_prepare;
  s->handle_timeout = log_proto_relay_dgram_client_handle_timeout;
  self->flush_without_saving = s->flush;
  s->flush = log_proto_relay_dgram_client_flush;
  s->restart_with_state = log_proto_relay_dgram_client_restart_with_state;
  s->free_fn = log_proto_relay_dgram_client_free;
  return s;
}
