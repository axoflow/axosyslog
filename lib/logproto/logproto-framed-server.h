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
#ifndef LOGPROTO_FRAMED_SERVER_H_INCLUDED
#define LOGPROTO_FRAMED_SERVER_H_INCLUDED

#include "logproto-server.h"

typedef enum
{
  LPFSS_FRAME_READ,
  LPFSS_FRAME_EXTRACT,
  LPFSS_MESSAGE_READ,
  LPFSS_MESSAGE_EXTRACT,
  LPFSS_TRIM_MESSAGE,
  LPFSS_TRIM_MESSAGE_READ,
  LPFSS_CONSUME_TRIMMED
} LogProtoFramedServerState;

/* Reads messages that are preceded by a header with their length.  The base
 * class implements the octet counting of RFC6587, descendants can use a frame
 * header of their own. */
typedef struct _LogProtoFramedServer LogProtoFramedServer;
struct _LogProtoFramedServer
{
  LogProtoServer super;

  /* Extract the frame header that starts at buffer_pos: store the length of
   * the message in frame_len and move buffer_pos after the header.  If the
   * header is still incomplete, set *need_more_data and don't move
   * buffer_pos, we'll be called again with more data in the buffer.
   *
   * Returns FALSE if the header is invalid, which closes the connection. */
  gboolean (*extract_frame_header)(LogProtoFramedServer *self, gboolean *need_more_data);

  /* the buffer must be able to hold a header this long */
  gsize max_frame_header_len;

  /* store the metadata of the message being returned in @aux */
  void (*get_message_aux)(LogProtoFramedServer *self, LogTransportAuxData *aux);

  LogProtoFramedServerState state;

  guchar *buffer;
  guint32 buffer_size, buffer_pos, buffer_end;
  guint32 frame_len;
  gboolean half_message_in_buffer;
  guint32 fetch_counter;

  /* auxiliary data (e.g. GSockAddr, other transport related meta
   * data) associated with the already buffered data */
  LogTransportAuxData buffer_aux;

  struct
  {
    StatsClusterKey *invalid_frame_header_key;
    StatsCounterItem *invalid_frame_header_counter;
  } metrics;
};

void log_proto_framed_server_handle_invalid_frame_header(LogProtoFramedServer *self, guint32 frame_start);
LogProtoStatus log_proto_framed_server_fetch_method(LogProtoServer *s, const guchar **msg, gsize *msg_len,
                                                    gboolean *may_read, LogTransportAuxData *aux,
                                                    Bookmark *bookmark);
void log_proto_framed_server_free_method(LogProtoServer *s);
void log_proto_framed_server_init(LogProtoFramedServer *self, LogTransport *transport,
                                  const LogProtoServerOptions *options, StatsClusterKeyBuilder *kb);
LogProtoServer *log_proto_framed_server_new(LogTransport *transport, const LogProtoServerOptions *options,
                                            StatsClusterKeyBuilder *kb);

#endif
