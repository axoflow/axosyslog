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
 */
#ifndef TRANSPORT_TRANSPORT_AUX_DATA_H_INCLUDED
#define TRANSPORT_TRANSPORT_AUX_DATA_H_INCLUDED

#include "gsockaddr.h"
#include "logmsg/nvtable.h"
#include <string.h>

typedef struct _LogTransportAuxData
{
  GSockAddr *peer_addr;
  GSockAddr *local_addr;
  struct timespec timestamp;
  gint proto;

  /* the ID that another syslog-ng has assigned to the message, rcptid is 0 if none */
  guint32 host_id;
  guint64 rcptid;

  /* NOTE: data must be the last one, only the used part of it is copied */
  gsize end_ptr;
  gchar data[1536];
} LogTransportAuxData;

static inline void
log_transport_aux_data_init(LogTransportAuxData *self)
{
  if (self)
    {
      self->peer_addr = NULL;
      self->local_addr = NULL;
      self->end_ptr = 0;
      self->timestamp.tv_sec = 0;
      self->timestamp.tv_nsec = 0;
      self->proto = 0;
      self->host_id = 0;
      self->rcptid = 0;
    }
}

static inline void
log_transport_aux_data_destroy(LogTransportAuxData *self)
{
  if (self)
    {
      g_sockaddr_unref(self->peer_addr);
      g_sockaddr_unref(self->local_addr);
    }
}

static inline void
log_transport_aux_data_reinit(LogTransportAuxData *self)
{
  log_transport_aux_data_destroy(self);
  log_transport_aux_data_init(self);
}

static inline void
log_transport_aux_data_copy(LogTransportAuxData *dst, LogTransportAuxData *src)
{
  log_transport_aux_data_destroy(dst);

  gsize data_to_copy = sizeof(*src) - sizeof(src->data) + src->end_ptr;

  if (dst)
    {
      memcpy(dst, src, data_to_copy);
      g_sockaddr_ref(dst->peer_addr);
      g_sockaddr_ref(dst->local_addr);
    }
}

static inline void
log_transport_aux_data_move(LogTransportAuxData *dst, LogTransportAuxData *src)
{
  log_transport_aux_data_destroy(dst);

  gsize data_to_copy = sizeof(*src) - sizeof(src->data) + src->end_ptr;

  if (dst)
    memcpy(dst, src, data_to_copy);
  log_transport_aux_data_init(src);
}

static inline void
log_transport_aux_data_set_peer_addr_ref(LogTransportAuxData *self, GSockAddr *peer_addr)
{
  if (!self)
    {
      g_sockaddr_unref(peer_addr);
      return;
    }

  if (self->peer_addr)
    g_sockaddr_unref(self->peer_addr);
  self->peer_addr = peer_addr;

}

static inline void
log_transport_aux_data_set_local_addr_ref(LogTransportAuxData *self, GSockAddr *local_addr)
{
  if (!self)
    {
      g_sockaddr_unref(local_addr);
      return;
    }

  if (self->local_addr)
    g_sockaddr_unref(self->local_addr);
  self->local_addr = local_addr;
}

static inline void
log_transport_aux_data_set_timestamp(LogTransportAuxData *self, const struct timespec *timestamp)
{
  if (self)
    self->timestamp = *timestamp;
}

static inline void
log_transport_aux_data_set_rcptid(LogTransportAuxData *self, guint32 host_id, guint64 rcptid)
{
  if (self)
    {
      self->host_id = host_id;
      self->rcptid = rcptid;
    }
}

/* value is always NUL terminated */
typedef void (*LogTransportAuxDataForeachFunc)(NVHandle handle, const gchar *value, gsize value_len,
                                               gpointer user_data);

void log_transport_aux_data_add_nv_pair(LogTransportAuxData *self, NVHandle handle,
                                        const gchar *value, gssize value_len);
void log_transport_aux_data_foreach(LogTransportAuxData *self, LogTransportAuxDataForeachFunc func,
                                    gpointer user_data);

#endif
