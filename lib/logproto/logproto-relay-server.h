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
#ifndef LOGPROTO_RELAY_SERVER_H_INCLUDED
#define LOGPROTO_RELAY_SERVER_H_INCLUDED

#include "logproto-server.h"

/* Receives messages along with their original metadata, see relay-header.h.
 *
 * NOTE: the sender is trusted to tell the truth about where the messages came
 * from, including the TLS identity of the original client. */
LogProtoServer *log_proto_relay_server_new(LogTransport *transport, const LogProtoServerOptions *options,
                                           StatsClusterKeyBuilder *kb);

#endif
