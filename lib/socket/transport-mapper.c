/*
 * Copyright (c) 2002-2013 Balabit
 * Copyright (c) 1998-2013 Balázs Scheidler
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

#include "transport-mapper.h"
#include "gprocess.h"
#include "gsockaddr.h"
#include "gsocket.h"
#include "messages.h"
#include "fdhelpers.h"
#include "transport/transport-socket.h"
#include "cfg.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

static gboolean
transport_mapper_privileged_bind(gint sock, GSockAddr *bind_addr)
{
  cap_t saved_caps;
  GIOStatus status;

  saved_caps = g_process_cap_save();
  g_process_enable_cap("cap_net_bind_service");
  g_process_enable_cap("cap_dac_override");

  status = g_bind(sock, bind_addr);

  g_process_cap_restore(saved_caps);
  return status == G_IO_STATUS_NORMAL;
}

gboolean
transport_mapper_open_socket(TransportMapper *self,
                             SocketOptions *socket_options,
                             GSockAddr *bind_addr,
                             GSockAddr *peer_addr,
                             AFSocketDirection dir,
                             int *fd)
{
  gint sock;

  sock = socket(self->address_family, self->sock_type, self->sock_proto);
  if (sock < 0)
    {
      msg_error("Error creating socket",
                evt_tag_error(EVT_TAG_OSERROR));
      goto error;
    }

  g_fd_set_nonblock(sock, TRUE);
  g_fd_set_cloexec(sock, TRUE);

  if (!socket_options_setup_socket(socket_options, sock, peer_addr, dir))
    goto error_close;

  if (!transport_mapper_privileged_bind(sock, bind_addr))
    {
      gchar buf[256];

      msg_error("Error binding socket",
                evt_tag_str("addr", g_sockaddr_format(bind_addr, buf, sizeof(buf), GSA_FULL)),
                evt_tag_error(EVT_TAG_OSERROR));
      goto error_close;
    }

  *fd = sock;
  return TRUE;

error_close:
  close(sock);
error:
  *fd = -1;
  return FALSE;
}

gboolean
transport_mapper_apply_transport_method(TransportMapper *self, GlobalConfig *cfg)
{
  return TRUE;
}

void
transport_mapper_set_transport(TransportMapper *self, const gchar *transport)
{
  g_free(self->transport);
  self->transport = g_strdup(transport);
}

void
transport_mapper_set_address_family(TransportMapper *self, gint address_family)
{
  self->address_family = address_family;
}

void
transport_mapper_set_client_proto_factory(TransportMapper *self, LogProtoClientFactory *proto_factory)
{
  self->client_proto_factory = proto_factory;
}

void
transport_mapper_set_server_proto_factory(TransportMapper *self, LogProtoServerFactory *proto_factory)
{
  self->server_proto_factory = proto_factory;
}

/* looks up the factory of logproto in the direction of the mapper, unless
 * it is already known */
static void
_lookup_proto_factory(TransportMapper *self, GlobalConfig *cfg)
{
  if (!self->logproto)
    return;

  switch (self->direction)
    {
    case AFSOCKET_DIR_SEND:
      if (!self->client_proto_factory)
        self->client_proto_factory = log_proto_client_get_factory(&cfg->plugin_context, self->logproto);
      break;
    case AFSOCKET_DIR_RECV:
      if (!self->server_proto_factory)
        self->server_proto_factory = log_proto_server_get_factory(&cfg->plugin_context, self->logproto);
      break;
    default:
      g_assert_not_reached();
    }
}

/* the default port of the protocol, 0 if it has none or it is not known */
gint
transport_mapper_get_proto_default_inet_port(const TransportMapper *self)
{
  switch (self->direction)
    {
    case AFSOCKET_DIR_SEND:
      return self->client_proto_factory ? self->client_proto_factory->default_inet_port : 0;
    case AFSOCKET_DIR_RECV:
      return self->server_proto_factory ? self->server_proto_factory->default_inet_port : 0;
    default:
      return 0;
    }
}

gboolean
transport_mapper_apply_transport(TransportMapper *self, GlobalConfig *cfg)
{
  if (!self->apply_transport(self, cfg))
    return FALSE;

  /* not finding the protocol is not an error here: not every user of the
   * mapper needs a factory (e.g. those constructing the protocol themselves) */
  _lookup_proto_factory(self, cfg);
  self->transport_name_len = self->transport_name ? strlen(self->transport_name) : 0;
  return TRUE;
}

void
transport_mapper_free_method(TransportMapper *self)
{
  g_free(self->transport);
  g_free(self->transport_name);
}

void
transport_mapper_init_instance(TransportMapper *self, const gchar *transport, AFSocketDirection direction)
{
  self->transport = g_strdup(transport);
  self->direction = direction;
  self->address_family = -1;
  self->sock_type = -1;
  self->free_fn = transport_mapper_free_method;
  self->apply_transport = transport_mapper_apply_transport_method;
}

void
transport_mapper_free(TransportMapper *self)
{
  if (self->free_fn)
    self->free_fn(self);

  g_free(self);
}
