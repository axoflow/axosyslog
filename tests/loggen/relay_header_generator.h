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
#ifndef LOGGEN_RELAY_HEADER_GENERATOR_H_INCLUDED
#define LOGGEN_RELAY_HEADER_GENERATOR_H_INCLUDED

#include "compat/glib.h"

/* Headers of transport(relay): each connection sends the messages of one
 * imaginary client.  The addresses and ports are optional. */
gboolean init_relay_headers(int nr_connections, const char *transport_name,
                            const char *src_ip, const char *src_port,
                            const char *dst_ip, const char *dst_port);
void free_relay_headers(void);

/* the same for all messages of the connection */
int get_relay_header_len(int connection);

/* @buffer must have room for get_relay_header_len() bytes */
void generate_relay_header(char *buffer, int connection, int message_len);

#endif
