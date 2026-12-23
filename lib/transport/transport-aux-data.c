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
#include "transport-aux-data.h"
#include "logmsg/logmsg.h"
#include "messages.h"

#include <sys/uio.h>

/* precedes each value in the data array */
typedef struct _LogTransportAuxDataNVPair
{
  NVHandle handle;
  guint32 value_len;
} LogTransportAuxDataNVPair;

void
log_transport_aux_data_add_nv_pair_by_handle(LogTransportAuxData *self, NVHandle handle,
                                             const gchar *value, gssize value_len)
{
  if (!self)
    return;

  if (value_len < 0)
    value_len = strlen(value);

  LogTransportAuxDataNVPair pair = { .handle = handle, .value_len = value_len };
  if (self->end_ptr + sizeof(pair) + value_len + 1 <= sizeof(self->data))
    {
      memcpy(&self->data[self->end_ptr], &pair, sizeof(pair));
      self->end_ptr += sizeof(pair);
      memcpy(&self->data[self->end_ptr], value, value_len);
      self->end_ptr += value_len;
      self->data[self->end_ptr++] = 0;
    }
  else
    {
      static gboolean warned = FALSE;

      if (!warned)
        {
          msg_notice("Transport aux data overflow, some fields may not be associated with the message, please increase aux buffer size",
                     evt_tag_int("aux_size", sizeof(self->data)));
          warned = TRUE;
        }
    }
}

void
log_transport_aux_data_add_nv_pair(LogTransportAuxData *self, const gchar *name, const gchar *value)
{
  if (!self)
    return;

  log_transport_aux_data_add_nv_pair_by_handle(self, log_msg_get_value_handle(name), value, -1);
}

void
log_transport_aux_data_foreach(LogTransportAuxData *self, LogTransportAuxDataForeachFunc func, gpointer user_data)
{
  if (!self)
    return;

  gsize pos = 0;
  while (pos < self->end_ptr)
    {
      LogTransportAuxDataNVPair pair;

      memcpy(&pair, &self->data[pos], sizeof(pair));
      pos += sizeof(pair);
      func(pair.handle, &self->data[pos], pair.value_len, user_data);
      pos += pair.value_len + 1;
    }
}
