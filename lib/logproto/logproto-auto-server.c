/*
 * Copyright (c) 2024 Balázs Scheidler <balazs.scheidler@axoflow.com>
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
#include "logproto-auto-server.h"
#include "logproto-text-server.h"
#include "logproto-framed-server.h"
#include "logproto.h"
#include "transport/logtransport.h"
#include "transport/transport-factory-tls.h"
#include "stats/stats-cluster-key-builder.h"
#include "logmsg/logmsg.h"
#include "messages.h"
#include "str-utils.h"

G_STATIC_ASSERT(LOG_TRANSPORT_RA_BUFFER_SIZE >= RFC6587_MAX_FRAME_LEN_DIGITS + 1);

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <ctype.h>

enum
{
  LPAS_FAILURE,
  LPAS_NEED_MORE_DATA,
  LPAS_SUCCESS,
};

typedef struct _LogProtoAutoServer
{
  LogProtoServer super;
  StatsClusterKeyBuilder *kb;

  gboolean tls_detected;
} LogProtoAutoServer;

static inline gint
_is_frame_octet_count(const gchar *detect_buffer, gsize detect_buffer_len)
{
  if (!ch_isdigit(detect_buffer[0]))
    return LPAS_FAILURE;

  for (gsize i = 1; i < detect_buffer_len; i++)
    {
      if (ch_isdigit(detect_buffer[i]) && i < RFC6587_MAX_FRAME_LEN_DIGITS)
        continue;

      if (detect_buffer[i] == ' ')
        return LPAS_SUCCESS;

      return LPAS_FAILURE;
    }

  return LPAS_NEED_MORE_DATA;
}

/* saved as the aux data of the connection, which is added to all of its messages */
static void
_save_transport_name(LogProtoAutoServer *self, gboolean framed)
{
  const LogProtoTransportNames *names = self->super.options->transport_names;
  const gchar *name;

  if (!names)
    return;

  if (framed)
    name = self->tls_detected ? names->framed_tls : names->framed_tcp;
  else
    name = self->tls_detected ? names->text_tls : names->text_tcp;

  log_transport_aux_data_add_nv_pair(&self->super.transport_stack.aux_data, LM_V_TRANSPORT, name, -1);
}

static LogProtoServer *
_construct_detected_proto(LogProtoAutoServer *self, const gchar *detect_buffer, gsize detect_buffer_len)
{
  gint fd = self->super.transport_stack.fd;

  switch (_is_frame_octet_count(detect_buffer, detect_buffer_len))
    {
    case LPAS_NEED_MORE_DATA:
      return NULL;
    case LPAS_SUCCESS:
      msg_debug("Auto-detected octet-counted-framing, using framed protocol",
                evt_tag_int("fd", fd));
      _save_transport_name(self, TRUE);
      return log_proto_framed_server_new(NULL, self->super.options, self->kb);
    default:
      break;
    }

  if (detect_buffer[0] == '<')
    {
      msg_debug("Auto-detected non-transparent-framing, using simple text protocol",
                evt_tag_int("fd", fd));
    }
  else
    {
      msg_debug("Unable to detect framing, falling back to simple text transport",
                evt_tag_int("fd", fd),
                evt_tag_mem("detect_buffer", detect_buffer, detect_buffer_len));
    }
  _save_transport_name(self, FALSE);
  return log_proto_text_server_new(NULL, self->super.options);
}

static gint
_is_tls_client_hello(const guchar *buf, gsize buf_len)
{
  /*
   * The first message on a TLS connection must be the client_hello, which
   * is a type of handshake record, and it cannot be compressed or
   * encrypted.  A plaintext record has this format:
   *
   *       0      byte    record_type      // 0x16 = handshake
   *       1      byte    major            // major protocol version
   *       2      byte    minor            // minor protocol version
   *     3-4      uint16  length           // size of the payload
   *       5      byte    handshake_type   // 0x01 = client_hello
   *       6      uint24  length           // size of the ClientHello
   *       9      byte    major            // major protocol version
   *      10      byte    minor            // minor protocol version
   *      11      uint32  gmt_unix_time
   *      15      byte    random_bytes[28]
   *              ...
   */
  if (buf_len < 1)
    return LPAS_NEED_MORE_DATA;

  /* 0x16 indicates a TLS handshake */
  if (buf[0] != 0x16)
    return LPAS_FAILURE;

  if (buf_len < 5)
    return LPAS_NEED_MORE_DATA;

  guint32 record_len = (buf[3] << 8) + buf[4];

  /* client_hello is at least 34 bytes */
  if (record_len < 34)
    return LPAS_FAILURE;

  if (buf_len < 6)
    return LPAS_NEED_MORE_DATA;

  /* is the handshake_type 0x01 == client_hello */
  if (buf[5] != 0x01)
    return FALSE;

  if (buf_len < 9)
    return LPAS_NEED_MORE_DATA;

  guint32 payload_size = (buf[6] << 16) + (buf[7] << 8) + buf[8];

  /* The message payload can't be bigger than the enclosing record */
  if (payload_size + 4 > record_len)
    return LPAS_FAILURE;
  return LPAS_SUCCESS;
}

static gint
_is_tls_client_alert(const guchar *buf, gsize buf_len, guint8 *alert, guint8 *desc)
{
  /*
   * The first message on a TLS connection must be the client_hello, which
   * is a type of handshake record, and it cannot be compressed or
   * encrypted.  A plaintext record has this format:
   *
   *       0      byte    record_type      // 0x15 = alert
   *       1      byte    major            // major protocol version
   *       2      byte    minor            // minor protocol version
   *     3-4      uint16  length           // size of the payload
   *       5      byte    alert
   *       6      byte    desc
   *              ...
   */
  if (buf_len < 1)
    return LPAS_NEED_MORE_DATA;

  /* 0x15 indicates a TLS handshake */
  if (buf[0] != 0x15)
    return LPAS_FAILURE;

  if (buf_len < 5)
    return LPAS_NEED_MORE_DATA;

  guint32 record_len = (buf[3] << 8) + buf[4];

  /* a protocol alert is 2 bytes */
  if (record_len != 2)
    return LPAS_FAILURE;

  if (buf_len < 7)
    return LPAS_NEED_MORE_DATA;

  *alert = buf[5];
  *desc = buf[6];
  return LPAS_SUCCESS;
}

static gboolean
_is_binary_data(const gchar *buf, gsize buf_len)
{
  for (gsize i = 0; i < buf_len; i++)
    {
      gchar c = buf[i];

      if (c >= 32)
        continue;

      if (isspace(c))
        continue;

      return TRUE;
    }
  return FALSE;
}

/* tls() puts a TLS factory on the stack, its optional() decides whether
 * plaintext connections are accepted besides TLS ones */
static gboolean
_is_plaintext_allowed(LogProtoAutoServer *self)
{
  LogTransportFactory *tls_factory = self->super.transport_stack.transport_factories[LOG_TRANSPORT_TLS];

  if (!tls_factory)
    return TRUE;
  return tls_context_is_optional(((LogTransportFactoryTLS *) tls_factory)->tls_context);
}

/* LPS_SUCCESS means the transport is settled and framing detection can follow */
static LogProtoStatus
_detect_transport(LogProtoAutoServer *self, const gchar *detect_buffer, gsize detect_buffer_len)
{
  if (self->tls_detected)
    return LPS_SUCCESS;

  switch (_is_tls_client_hello((const guchar *) detect_buffer, detect_buffer_len))
    {
    case LPAS_NEED_MORE_DATA:
      return LPS_AGAIN;
    case LPAS_SUCCESS:
      self->tls_detected = TRUE;
      /* this is a TLS handshake! let's switch to TLS */
      if (log_transport_stack_switch(&self->super.transport_stack, LOG_TRANSPORT_TLS))
        {
          msg_debug("TLS handshake detected, switching to TLS");
          return LPS_AGAIN;
        }
      else
        {
          msg_error("TLS handshake detected, unable to switch to TLS, no tls() options specified");
          return LPS_ERROR;
        }
      break;
    default:
      break;
    }

  guint8 alert_level = 0, alert_desc = 0;
  switch (_is_tls_client_alert((const guchar *) detect_buffer, detect_buffer_len, &alert_level, &alert_desc))
    {
    case LPAS_NEED_MORE_DATA:
      return LPS_AGAIN;
    case LPAS_SUCCESS:
      self->tls_detected = TRUE;
      /* this is a TLS alert */
      msg_error("TLS alert detected instead of ClientHello, rejecting connection",
                evt_tag_int("alert_level", alert_level),
                evt_tag_str("alert_desc", ERR_reason_error_string(ERR_PACK(ERR_LIB_SSL, NULL, alert_desc + SSL_AD_REASON_OFFSET))));
      return LPS_ERROR;
    default:
      break;
    }

  if (!_is_plaintext_allowed(self))
    {
      msg_error("Non-TLS connection detected, but tls() requires TLS on this transport(auto) source, "
                "use tls(optional(yes)) to accept plaintext connections as well, rejecting connection",
                evt_tag_int("fd", self->super.transport_stack.fd));
      return LPS_ERROR;
    }

  return LPS_SUCCESS;
}

static LogProtoPrepareAction
log_proto_auto_server_poll_prepare(LogProtoServer *s, GIOCondition *cond, gint *timeout G_GNUC_UNUSED)
{
  LogProtoAutoServer *self = (LogProtoAutoServer *) s;

  /* LPPA_FORCE_SCHEDULE_FETCH based on log_transport_stack_poll_prepare()
   * should NOT be requested here as read_ahead() is used */
  log_transport_stack_poll_prepare(&self->super.transport_stack, cond);

  if (*cond == 0)
    *cond = G_IO_IN;

  return LPPA_POLL_IO;
}

static LogProtoStatus
log_proto_auto_server_fetch(LogProtoServer *s, const guchar **msg, gsize *msg_len,
                            gboolean *may_read, LogTransportAuxData *aux, Bookmark *bookmark)
{
  LogProtoAutoServer *self = (LogProtoAutoServer *) s;

  *msg = NULL;
  *msg_len = 0;

  gint rc;
  const gchar *detect_buffer = log_transport_stack_look_ahead(&self->super.transport_stack, &rc);

  if (rc == 0)
    return LPS_EOF;
  else if (rc < 0)
    {
      if (errno == EAGAIN)
        return LPS_AGAIN;
      return LPS_ERROR;
    }

  LogProtoStatus status = _detect_transport(self, detect_buffer, rc);
  if (status != LPS_SUCCESS)
    return status;

  if (_is_binary_data(detect_buffer, rc))
    {
      msg_error("Binary data detected during protocol auto-detection, but none of the "
                "recognized protocols match. Make sure your syslog client talks some "
                "form of syslog, rejecting connection",
                evt_tag_mem("detect_buffer", detect_buffer, rc),
                evt_tag_int("fd", self->super.transport_stack.fd));
      return LPS_ERROR;
    }

  self->super.proto_replacement = _construct_detected_proto(self, detect_buffer, rc);

  return LPS_AGAIN;
}

static void
log_proto_auto_server_free(LogProtoServer *s)
{
  LogProtoAutoServer *self = (LogProtoAutoServer *) s;

  if (self->kb)
    stats_cluster_key_builder_free(self->kb);

  log_proto_server_free_method(s);
}

LogProtoServer *
log_proto_auto_server_new(LogTransport *transport, const LogProtoServerOptions *options,
                          StatsClusterKeyBuilder *kb)
{
  LogProtoAutoServer *self = g_new0(LogProtoAutoServer, 1);

  /* we are not using our own transport stack, transport is to be passed to
   * the LogProto implementation once we finished with detection */

  log_proto_server_init(&self->super, transport, options);
  self->super.fetch = log_proto_auto_server_fetch;
  self->super.poll_prepare = log_proto_auto_server_poll_prepare;
  self->super.free_fn = log_proto_auto_server_free;
  self->kb = kb ? stats_cluster_key_builder_clone(kb) : NULL;
  return &self->super;
}
