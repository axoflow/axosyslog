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
#ifndef LOGPROTO_RELAY_DGRAM_SERVER_H_INCLUDED
#define LOGPROTO_RELAY_DGRAM_SERVER_H_INCLUDED

#include "logproto-server.h"

/* The datagram variant of logproto-relay-server.h, for transport(relay-udp):
 * each datagram consists of a header and a single message.
 *
 * NOTE: the address of a datagram is easy to forge, so anyone who is able to
 * send packets to the port can claim that a message came from any client.
 * The network between the relays and the receiver has to be isolated. */
LogProtoServer *log_proto_relay_dgram_server_new(LogTransport *transport, const LogProtoServerOptions *options,
                                                 StatsClusterKeyBuilder *kb);

#endif
