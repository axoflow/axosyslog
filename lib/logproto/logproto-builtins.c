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
#include "logproto-dgram-server.h"
#include "logproto-text-client.h"
#include "logproto-text-server.h"
#include "logproto-framed-client.h"
#include "logproto-framed-server.h"
#include "logproto-auto-server.h"
#include "logproto-relay-client.h"
#include "logproto-relay-dgram-server.h"
#include "logproto-relay-server.h"
#include "relay-header.h"
#include "plugin.h"
#include "plugin-types.h"

/* This module defines various core-implemented LogProto implementations as
 * plugins, so that modules may find them, dynamically based on their plugin
 * name */

DEFINE_LOG_PROTO_SERVER(log_proto_dgram);
DEFINE_LOG_PROTO_CLIENT(log_proto_text);
DEFINE_LOG_PROTO_SERVER(log_proto_text);
DEFINE_LOG_PROTO_SERVER(log_proto_text_with_nuls);
DEFINE_LOG_PROTO_SERVER(log_proto_nul_terminated);
DEFINE_LOG_PROTO_CLIENT(log_proto_framed);
DEFINE_LOG_PROTO_SERVER_WITH_KB(log_proto_framed);
DEFINE_LOG_PROTO_SERVER_WITH_KB(log_proto_auto);
DEFINE_LOG_PROTO_CLIENT(log_proto_relay);
DEFINE_LOG_PROTO_SERVER_WITH_KB(log_proto_relay);
DEFINE_LOG_PROTO_CLIENT(log_proto_relay_dgram, .max_header_len = RELAY_HEADER_MAX_LEN);
DEFINE_LOG_PROTO_SERVER_WITH_KB(log_proto_relay_dgram, .stateful = TRUE);

static Plugin framed_server_plugins[] =
{
  /* there's no separate client side for the 'dgram' transport */
  LOG_PROTO_CLIENT_PLUGIN(log_proto_text, "dgram"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_dgram, "dgram"),
  LOG_PROTO_CLIENT_PLUGIN(log_proto_text, "text"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_text, "text"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_text_with_nuls, "text-with-nuls"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_nul_terminated, "nul-terminated"),
  LOG_PROTO_CLIENT_PLUGIN(log_proto_framed, "framed"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_framed, "framed"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_auto, "auto"),
  LOG_PROTO_CLIENT_PLUGIN(log_proto_relay, "relay"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_relay, "relay"),
  LOG_PROTO_CLIENT_PLUGIN(log_proto_relay_dgram, "relay-udp"),
  LOG_PROTO_SERVER_PLUGIN(log_proto_relay_dgram, "relay-udp"),
};

void
log_proto_register_builtin_plugins(PluginContext *context)
{
  plugin_register(context, framed_server_plugins, G_N_ELEMENTS(framed_server_plugins));
}
