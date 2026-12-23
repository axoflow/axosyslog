/*
 * Copyright (c) 2002-2012 Balabit
 * Copyright (c) 1998-2012 Balázs Scheidler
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

#include "afinet-dest.h"
#include "socket/transport-mapper-inet.h"
#include "socket/socket-options-inet.h"
#include "messages.h"
#include "gprocess.h"
#include "compat/openssl_support.h"
#include "socket/afsocket-signals.h"
#include "transport/transport-tls.h"
#include "transport/transport-stack.h"
#if SYSLOG_NG_ENABLE_SPOOF_SOURCE
#include "logproto-spoof-source-client.h"
#endif

#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>

static const gint MAX_UDP_PAYLOAD_SIZE = 65507;

typedef struct _AFInetDestKeptAliveConnection
{
  AFSocketDestKeptAliveConnection super;
  gchar *hostname;
} AFInetDestKeptAliveConnection;

typedef struct _AFInetDestDriverTLSVerifyData
{
  TLSContext *tls_context;
  gchar *hostname;
  SignalSlotConnector *signal_connector;
} AFInetDestDriverTLSVerifyData;

void
afinet_dd_set_localip(LogDriver *s, gchar *ip)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  if (self->bind_ip)
    g_free(self->bind_ip);
  self->bind_ip = g_strdup(ip);
}

void
afinet_dd_set_localport(LogDriver *s, gchar *service)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  if (self->bind_port)
    g_free(self->bind_port);
  self->bind_port = g_strdup(service);
}

void
afinet_dd_set_destport(LogDriver *s, gchar *service)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  if (self->dest_port)
    g_free(self->dest_port);
  self->dest_port = g_strdup(service);
}

void
afinet_dd_set_spoof_source(LogDriver *s, gboolean enable)
{
#if SYSLOG_NG_ENABLE_SPOOF_SOURCE
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  self->spoof_source = enable;
#else
  msg_error("Error enabling spoof-source, you need to compile syslog-ng with --enable-spoof-source");
#endif
}

void
afinet_dd_set_spoof_source_max_msglen(LogDriver *s, guint max_msglen)
{
#if SYSLOG_NG_ENABLE_SPOOF_SOURCE
  AFInetDestDriver *self = (AFInetDestDriver *) s;
  gint af_max_dgram_size = 0;

  /* maximum ip datagram is 65535, minus IP + UDP header */
  switch (self->super.transport_mapper->address_family)
    {
    case AF_INET6:
      af_max_dgram_size = 65535 - 40 - 8;
      break;
    case AF_INET:
      af_max_dgram_size = 65535 - 20 - 8;
      break;
    default:
      g_assert_not_reached();
    }
  if (max_msglen > af_max_dgram_size)
    {
      msg_warning("spoof-source-max-msglen() value is too large, limiting to the maximum value",
                  evt_tag_int("value", max_msglen),
                  evt_tag_int("maximum", af_max_dgram_size));
      max_msglen = af_max_dgram_size;
    }

  self->spoof_source_max_msglen = max_msglen;
#endif
}

static gint
afinet_dd_verify_callback(gint ok, X509_STORE_CTX *ctx, gpointer user_data)
{
  AFInetDestDriverTLSVerifyData *self G_GNUC_UNUSED = (AFInetDestDriverTLSVerifyData *) user_data;

  X509 *current_cert = X509_STORE_CTX_get_current_cert(ctx);
  X509 *cert = X509_STORE_CTX_get0_cert(ctx);

  if (ok && current_cert == cert)
    {
      ok = tls_context_verify_peer(self->tls_context, cert, self->hostname);
      if (ok)
        {
          AFSocketTLSCertificateValidationSignalData signal_data = {0};
          signal_data.ctx = ctx;
          signal_data.tls_context = self->tls_context;

          EMIT(self->signal_connector, signal_afsocket_tls_certificate_validation,
               &signal_data);
          ok = !signal_data.failure;
        }
    }

  return ok;
}

static AFInetDestDriverTLSVerifyData *
afinet_dd_tls_verify_data_new(TLSContext *ctx, const gchar *hostname, SignalSlotConnector *signal_connector)
{
  AFInetDestDriverTLSVerifyData *self = g_new0(AFInetDestDriverTLSVerifyData, 1);

  self->tls_context = tls_context_ref(ctx);
  self->hostname = g_strdup(hostname);
  self->signal_connector = signal_connector;
  return self;
}

static void
afinet_dd_tls_verify_data_free(gpointer s)
{
  AFInetDestDriverTLSVerifyData *self = (AFInetDestDriverTLSVerifyData *)s;

  g_assert(self);

  if (self)
    {
      tls_context_unref(self->tls_context);
      g_free(self->hostname);
      g_free(self);
    }
}

static gboolean
_is_tls_used(const AFInetDestDriver *self)
{
  TransportMapperInet *transport_mapper_inet = (TransportMapperInet *) self->super.transport_mapper;

  return transport_mapper_inet->tls_context != NULL;
}

static gboolean
_is_failover_used(const AFInetDestDriver *self)
{
  return self->failover != NULL;
}

static const gchar *
_afinet_dd_get_hostname(const AFInetDestDriver *self)
{
  if (!_is_failover_used(self))
    return self->primary;

  return afinet_dd_failover_get_hostname(self->failover);
}

void
afinet_dd_set_tls_context(LogDriver *s, TLSContext *tls_context)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;
  transport_mapper_inet_set_tls_context((TransportMapperInet *) self->super.transport_mapper, tls_context);
}

void
afinet_dd_setup_tls_verifier(AFInetDestDriver *self)
{
  TransportMapperInet *transport_mapper_inet = (TransportMapperInet *) self->super.transport_mapper;

  AFInetDestDriverTLSVerifyData *verify_data;
  const gchar *server_name = tls_context_get_server_name(transport_mapper_inet->tls_context);
  if (!server_name)
    server_name = _afinet_dd_get_hostname(self);

  verify_data = afinet_dd_tls_verify_data_new(transport_mapper_inet->tls_context, server_name,
                                              self->super.super.super.signal_slot_connector);
  TLSVerifier *verifier = tls_verifier_new(afinet_dd_verify_callback, verify_data, afinet_dd_tls_verify_data_free);

  transport_mapper_inet_set_tls_verifier(transport_mapper_inet, verifier);
}

static AFInetDestDriverTLSVerifyData *
_get_tls_verify_data (TLSVerifier *verifier)
{
  return (AFInetDestDriverTLSVerifyData *)verifier->verify_data;
}

void
afinet_dd_enable_failover(LogDriver *s)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;
  if (self->failover)
    return;
  self->failover = afinet_dd_failover_new(self->primary);
}

void
afinet_dd_add_failovers(LogDriver *s, GList *failovers)
{
  AFInetDestDriver *self = (AFInetDestDriver *)s;
  g_assert(self->failover != NULL);
  afinet_dd_failover_add_servers(self->failover, failovers);
}

void
afinet_dd_fail_back_to_primary(gpointer s, gint fd, GSockAddr *saddr)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  if (_is_tls_used(self))
    afinet_dd_setup_tls_verifier(self);

  afsocket_dd_connected_with_fd(s, fd, saddr);
}

void
afinet_dd_enable_failback(LogDriver *s)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;
  g_assert(self->failover != NULL);
  afinet_dd_failover_enable_failback(self->failover, &self->super, afinet_dd_fail_back_to_primary);
}

void
afinet_dd_set_failback_tcp_probe_interval(LogDriver *s, gint tcp_probe_interval)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;
  afinet_dd_failover_set_tcp_probe_interval(self->failover, tcp_probe_interval);
}

void
afinet_dd_set_failback_successful_probes_required(LogDriver *s, gint successful_probes_required)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;
  afinet_dd_failover_set_successful_probes_required(self->failover, successful_probes_required);
}

static gint
_determine_port(const AFInetDestDriver *self)
{
  return afinet_determine_port(self->super.transport_mapper, self->dest_port);
}

static gboolean
_setup_bind_addr(AFInetDestDriver *self)
{
  g_sockaddr_unref(self->super.bind_addr);
  self->super.bind_addr = NULL;

  if (!resolve_hostname_to_sockaddr(&self->super.bind_addr, self->super.transport_mapper->address_family, self->bind_ip))
    return FALSE;

  if (self->bind_port)
    g_sockaddr_set_port(self->super.bind_addr, afinet_lookup_service(self->super.transport_mapper, self->bind_port));

  return TRUE;
}

static gboolean
_already_connected_to_destination(AFInetDestDriver *self)
{
  return log_writer_opened(self->super.writer);
}

static gboolean
_setup_dest_addr(AFInetDestDriver *self)
{
  if (_already_connected_to_destination(self))
    return TRUE;

  g_sockaddr_unref(self->super.dest_addr);
  self->super.dest_addr = NULL;

  if (!resolve_hostname_to_sockaddr(&self->super.dest_addr, self->super.transport_mapper->address_family,
                                    _afinet_dd_get_hostname(self)))
    return FALSE;

  if (!self->dest_port)
    {
      const gchar *port_change_warning = transport_mapper_inet_get_port_change_warning(self->super.transport_mapper);

      if (port_change_warning)
        {
          msg_warning(port_change_warning,
                      evt_tag_str("id", self->super.super.super.id));
        }
    }

  g_sockaddr_set_port(self->super.dest_addr, _determine_port(self));

  return TRUE;
}

static gboolean
afinet_dd_setup_addresses(AFSocketDestDriver *s)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  if (!afsocket_dd_setup_addresses_method(s))
    return FALSE;

  if (self->super.proto_factory->default_inet_port)
    transport_mapper_inet_set_server_port(self->super.transport_mapper, self->super.proto_factory->default_inet_port);

  if (!_setup_bind_addr(self))
    return FALSE;

  if (_is_failover_used(self))
    afinet_dd_failover_next(self->failover);

  if (_is_tls_used(self))
    afinet_dd_setup_tls_verifier(self);

  if (!_setup_dest_addr(self))
    return FALSE;

  iv_invalidate_now();
  return TRUE;
}

static const gchar *
_format_dest_name(const AFInetDestDriver *self, const gchar *hostname, gchar *buf, gsize buf_len)
{
  if (strchr(hostname, ':') != NULL)
    g_snprintf(buf, buf_len, "[%s]:%d", hostname, _determine_port(self));
  else
    g_snprintf(buf, buf_len, "%s:%d", hostname, _determine_port(self));
  return buf;
}

static const gchar *
afinet_dd_get_dest_name(const AFSocketDestDriver *s)
{
  const AFInetDestDriver *self = (const AFInetDestDriver *)s;
  static gchar buf[256];

  return _format_dest_name(self, _afinet_dd_get_hostname(self), buf, sizeof(buf));
}

typedef struct _ForeachDestNameArgs
{
  const AFInetDestDriver *self;
  void (*func)(const gchar *dest_name, gpointer user_data);
  gpointer user_data;
} ForeachDestNameArgs;

static void
_call_with_dest_name(gpointer hostname, gpointer user_data)
{
  ForeachDestNameArgs *args = (ForeachDestNameArgs *) user_data;
  gchar buf[256];

  args->func(_format_dest_name(args->self, (const gchar *) hostname, buf, sizeof(buf)), args->user_data);
}

static void
afinet_dd_foreach_dest_name(const AFSocketDestDriver *s, void (*func)(const gchar *dest_name, gpointer user_data),
                            gpointer user_data)
{
  const AFInetDestDriver *self = (const AFInetDestDriver *)s;

  if (!_is_failover_used(self))
    {
      func(afinet_dd_get_dest_name(s), user_data);
      return;
    }

  ForeachDestNameArgs args = { .self = self, .func = func, .user_data = user_data };
  afinet_dd_failover_foreach_hostname(self->failover, _call_with_dest_name, &args);
}

static gboolean
afinet_dd_deinit(LogPipe *s)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  if (_is_failover_used(self))
    afinet_dd_failover_deinit(self->failover);

  return afsocket_dd_deinit(s);
}

static gboolean
afinet_dd_init(LogPipe *s)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

#if SYSLOG_NG_ENABLE_SPOOF_SOURCE
  if (self->spoof_source)
    self->super.connections_kept_alive_across_reloads = TRUE;
#endif

  if (!afsocket_dd_init(s))
    return FALSE;

  if (self->super.transport_mapper->sock_type == SOCK_DGRAM)
    {
      if (self->super.writer_options.truncate_size == -1)
        {
          self->super.writer_options.truncate_size = MAX_UDP_PAYLOAD_SIZE;
        }
    }

  if (_is_failover_used(self))
    {
      FailoverTransportMapper ftm =
      {
        .transport_mapper = self->super.transport_mapper,
        .socket_options = self->super.socket_options,
        .dest_port = self->dest_port,
        .bind_ip = self->bind_ip,
        .bind_port = self->bind_port
      };

      afinet_dd_failover_init(self->failover, s->expr_node, &ftm);
    }

  return TRUE;
}

#if SYSLOG_NG_ENABLE_SPOOF_SOURCE
static LogProtoClient *
afinet_dd_construct_proto(AFSocketDestDriver *s, gint fd)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  if (self->spoof_source && self->super.transport_mapper->sock_type == SOCK_DGRAM)
    {
      LogProtoClient *proto = log_proto_spoof_source_client_new(
                                self->super.bind_addr->sa.sa_family,
                                &self->super.writer_options.proto_options.super,
                                self->super.dest_addr,
                                self->spoof_source_max_msglen
                              );

      if (proto)
        {
          if (!transport_mapper_setup_stack(self->super.transport_mapper, &proto->transport_stack, fd))
            {
              log_proto_client_free(proto);
              return afsocket_dd_construct_proto_method(s, fd);
            }
          return proto;
        }
    }

  return afsocket_dd_construct_proto_method(s, fd);
}
#endif

void
afinet_dd_free(LogPipe *s)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  g_free(self->primary);
  afinet_dd_failover_free(self->failover);

  g_free(self->bind_ip);
  g_free(self->bind_port);
  g_free(self->dest_port);
  afsocket_dd_free(s);
}

gboolean
afinet_dd_should_restore_connection(AFSocketDestDriver *s, AFSocketDestKeptAliveConnection *c)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;
  AFInetDestKeptAliveConnection *conn = (AFInetDestKeptAliveConnection *) c;

  if (g_strcmp0(_afinet_dd_get_hostname(self), conn->hostname) != 0)
    return FALSE;

  return afsocket_dd_should_restore_connection_method(&self->super, c);
}

static void
afinet_dd_restore_connection(AFSocketDestDriver *s, AFSocketDestKeptAliveConnection *item)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  LogWriter *writer = item->writer;

  if (!writer)
    goto exit;

  LogProtoClient *proto = log_writer_get_proto(writer);

  if (!proto)
    goto exit;

  LogTransport *transport = log_transport_stack_get_transport(&proto->transport_stack, LOG_TRANSPORT_TLS);

  if (transport)
    {
      TLSSession *session = log_tansport_tls_get_session(transport);
      AFInetDestDriverTLSVerifyData *verify_data = _get_tls_verify_data (session->verifier);
      verify_data->signal_connector = self->super.super.super.signal_slot_connector;
    }

exit:
  afsocket_dd_restore_connection_method(&self->super, item);
}

static void
_kept_alive_connection_free(AFSocketDestKeptAliveConnection *s)
{
  AFInetDestKeptAliveConnection *self = (AFInetDestKeptAliveConnection *) s;

  g_free(self->hostname);

  afsocket_kept_alive_connection_free_method(&self->super);
}

static AFInetDestKeptAliveConnection *
_kept_alive_connection_new(const gchar *transport, const gchar *proto, const gchar *hostname,
                           GSockAddr *dest_addr, LogWriter *writer)
{
  AFInetDestKeptAliveConnection *self = g_new(AFInetDestKeptAliveConnection, 1);
  afsocket_kept_alive_connection_init_instance(&self->super, transport, proto, dest_addr, writer);

  self->super.free_fn = _kept_alive_connection_free;

  self->hostname = g_strdup(hostname);

  return self;
}

static void
afinet_dd_save_connection(AFSocketDestDriver *s)
{
  AFInetDestDriver *self = (AFInetDestDriver *) s;

  const gchar *transport = transport_mapper_get_transport(self->super.transport_mapper);
  const gchar *proto = transport_mapper_get_logproto(self->super.transport_mapper);
  AFInetDestKeptAliveConnection *item = _kept_alive_connection_new(transport, proto, _afinet_dd_get_hostname(self),
                                        self->super.dest_addr, self->super.writer);

  afsocket_dd_save_connection(&self->super, &item->super);
}

static AFInetDestDriver *
afinet_dd_new_instance(TransportMapper *transport_mapper, gchar *hostname, const gchar *driver_name, GlobalConfig *cfg)
{
  AFInetDestDriver *self = g_new0(AFInetDestDriver, 1);

  afsocket_dd_init_instance(&self->super, socket_options_inet_new(), transport_mapper, driver_name, cfg);
  self->super.super.super.super.init = afinet_dd_init;
  self->super.super.super.super.deinit = afinet_dd_deinit;
  self->super.super.super.super.free_fn = afinet_dd_free;
  self->super.setup_addresses = afinet_dd_setup_addresses;
  self->super.get_dest_name = afinet_dd_get_dest_name;
  self->super.foreach_dest_name = afinet_dd_foreach_dest_name;
  self->super.should_restore_connection = afinet_dd_should_restore_connection;
  self->super.restore_connection = afinet_dd_restore_connection;
  self->super.save_connection = afinet_dd_save_connection;
#if SYSLOG_NG_ENABLE_SPOOF_SOURCE
  self->super.construct_proto = afinet_dd_construct_proto;
  self->spoof_source_max_msglen = 1024;
#endif

  self->primary = g_strdup(hostname);
  return self;
}

AFInetDestDriver *
afinet_dd_new_tcp(gchar *host, GlobalConfig *cfg)
{
  return afinet_dd_new_instance(transport_mapper_tcp_new(), host, "tcp", cfg);
}

AFInetDestDriver *
afinet_dd_new_tcp6(gchar *host, GlobalConfig *cfg)
{
  return afinet_dd_new_instance(transport_mapper_tcp6_new(), host, "tcp6", cfg);
}

AFInetDestDriver *
afinet_dd_new_udp(gchar *host, GlobalConfig *cfg)
{
  return afinet_dd_new_instance(transport_mapper_udp_new(), host, "udp", cfg);
}

AFInetDestDriver *
afinet_dd_new_udp6(gchar *host, GlobalConfig *cfg)
{
  return afinet_dd_new_instance(transport_mapper_udp6_new(), host, "udp6", cfg);
}

static guint32
afinet_dd_get_syslog_writer_flags(AFSocketDestDriver *s)
{
  return afsocket_dd_get_construct_writer_flags_method(s) | LW_SYSLOG_PROTOCOL;
}


AFInetDestDriver *
afinet_dd_new_syslog(gchar *host, GlobalConfig *cfg)
{
  AFInetDestDriver *self = afinet_dd_new_instance(transport_mapper_syslog_new(), host, "syslog", cfg);

  self->super.get_construct_writer_flags = afinet_dd_get_syslog_writer_flags;
  return self;
}

AFInetDestDriver *
afinet_dd_new_network(gchar *host, GlobalConfig *cfg)
{
  return afinet_dd_new_instance(transport_mapper_network_new(), host, "network", cfg);
}
