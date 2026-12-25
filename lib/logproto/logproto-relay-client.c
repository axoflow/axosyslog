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

  /* relay-udp only */
  gboolean (*poll_prepare_without_heartbeat)(LogProtoClient *s, GIOCondition *cond, GIOCondition *idle_cond,
                                             gint *timeout);
} LogProtoRelayClient;

/* Not done before the first message, when the previous connection has already
 * released the stream for sure. */
static void
_acquire_stream(LogProtoRelayClient *self)
{
  if (self->next.stream_id == 0 && self->stream_name)
    relay_stream_acquire(self->stream_name, &self->next);
}

static void
_release_stream(LogProtoRelayClient *self)
{
  if (self->next.stream_id == 0)
    return;

  /* the messages that were not written completely will be sent again */
  self->next.number -= self->super.batch.count - self->super.batch.acked;
  relay_stream_release(self->stream_name, &self->next);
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

static gboolean
log_proto_relay_dgram_client_handle_timeout(LogProtoClient *s)
{
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;
  guchar heartbeat[RELAY_HEADER_MAX_LEN];

  _acquire_stream(self);
  if (self->next.stream_id != 0)
    {
      gsize len = relay_header_format_heartbeat(&self->next, heartbeat);

      /* just like a message, it may be lost: the next one will do */
      if (log_transport_stack_write(&s->transport_stack, heartbeat, len) < 0)
        msg_debug("Error sending a heartbeat on transport(relay-udp)",
                  evt_tag_int(EVT_TAG_FD, s->transport_stack.fd),
                  evt_tag_error(EVT_TAG_OSERROR));
    }
  return TRUE;
}

LogProtoClient *
log_proto_relay_dgram_client_new(LogTransport *transport, const LogProtoClientOptions *options)
{
  LogProtoClient *s = log_proto_relay_client_new(transport, options);
  LogProtoRelayClient *self = (LogProtoRelayClient *) s;

  self->poll_prepare_without_heartbeat = s->poll_prepare;
  s->poll_prepare = log_proto_relay_dgram_client_poll_prepare;
  s->handle_timeout = log_proto_relay_dgram_client_handle_timeout;
  return s;
}
