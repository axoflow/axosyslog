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

#ifndef AFSOCKET_DEST_H_INCLUDED
#define AFSOCKET_DEST_H_INCLUDED

#include "afsocket.h"
#include "socket/socket-options.h"
#include "socket/transport-mapper.h"
#include "driver.h"
#include "logwriter.h"
#include "endpoint/endpoint.h"

#include <iv.h>
#include <iv_event.h>

typedef struct _AFSocketDestDriver AFSocketDestDriver;
typedef struct _AFSocketDestKeptAliveConnection AFSocketDestKeptAliveConnection;

typedef enum
{
  AFSOCKET_DD_CONNECTION_FAILURE_REFUSED,
  AFSOCKET_DD_CONNECTION_FAILURE_TIMEOUT,
  AFSOCKET_DD_CONNECTION_FAILURE_NO_ROUTE,
  AFSOCKET_DD_CONNECTION_FAILURE_RESET,
  AFSOCKET_DD_CONNECTION_FAILURE_EOF,
  AFSOCKET_DD_CONNECTION_FAILURE_RESOLVE,
  AFSOCKET_DD_CONNECTION_FAILURE_ERROR,
  AFSOCKET_DD_CONNECTION_FAILURE_MAX
} AFSocketDestConnectionFailure;

struct _AFSocketDestDriver
{
  LogDestDriver super;

  guint
  connections_kept_alive_across_reloads:1;
  gint fd;
  LogWriter *writer;
  LogWriterOptions writer_options;
  LogProtoClientFactory *proto_factory;

  GSockAddr *bind_addr;
  GSockAddr *dest_addr;
  gboolean connection_initialized;
  struct iv_fd connect_fd;
  struct iv_timer reconnect_timer;
  SocketOptions *socket_options;
  TransportMapper *transport_mapper;
  gchar *driver_name;

  /* the endpoint we are currently sending to; with failover(servers()) we
   * may have targeted several, their reporters are kept until deinit, as
   * the source threads read @endpoint_reporter without locking */
  LogDestEndpointReporter *endpoint_reporter;
  GPtrArray *endpoint_reporters;
  struct iv_event endpoint_wakeup;
  gboolean endpoint_wakeup_registered;

  struct
  {
    StatsCounterItem *output_unreachable;
    StatsCounterItem *output_connection_failures[AFSOCKET_DD_CONNECTION_FAILURE_MAX];
  } metrics;

  LogWriter *(*construct_writer)(AFSocketDestDriver *self);
  LogProtoClient *(*construct_proto)(AFSocketDestDriver *self, gint fd);
  guint32 (*get_construct_writer_flags)(AFSocketDestDriver *self);
  gboolean (*setup_addresses)(AFSocketDestDriver *s);
  const gchar *(*get_dest_name)(const AFSocketDestDriver *s);
  /* optional: all the destinations the driver may send to, e.g. the
   * failover servers, defaults to the current one, see get_dest_name() */
  void (*foreach_dest_name)(const AFSocketDestDriver *s, void (*func)(const gchar *dest_name, gpointer user_data),
                            gpointer user_data);

  void (*save_connection)(AFSocketDestDriver *s);
  gboolean (*should_restore_connection)(AFSocketDestDriver *s, AFSocketDestKeptAliveConnection *c);
  void (*restore_connection)(AFSocketDestDriver *s, AFSocketDestKeptAliveConnection *c);
};

struct _AFSocketDestKeptAliveConnection
{
  gchar *transport;
  gchar *proto;

  GSockAddr *dest_addr;
  LogWriter *writer;

  void (*free_fn)(AFSocketDestKeptAliveConnection *s);
};


static inline LogWriter *
afsocket_dd_construct_writer(AFSocketDestDriver *self)
{
  return self->construct_writer(self);
}

static inline gboolean
afsocket_dd_setup_addresses(AFSocketDestDriver *s)
{
  return s->setup_addresses(s);
}

static inline const gchar *
afsocket_dd_get_dest_name(const AFSocketDestDriver *s)
{
  return s->get_dest_name(s);
}

LogWriter *afsocket_dd_construct_writer_method(AFSocketDestDriver *self);
LogProtoClient *afsocket_dd_construct_proto_method(AFSocketDestDriver *self, gint fd);
guint32 afsocket_dd_get_construct_writer_flags_method(AFSocketDestDriver *self);
gboolean afsocket_dd_setup_addresses_method(AFSocketDestDriver *self);
void afsocket_dd_set_keep_alive(LogDriver *self, gint enable);
void afsocket_dd_init_instance(AFSocketDestDriver *self, SocketOptions *socket_options,
                               TransportMapper *transport_mapper, const gchar *driver_name,
                               GlobalConfig *cfg);
void afsocket_dd_reconnect(AFSocketDestDriver *self);
void afsocket_dd_stop_watches(AFSocketDestDriver *self);

gboolean afsocket_dd_init(LogPipe *s);
gboolean afsocket_dd_deinit(LogPipe *s);
void afsocket_dd_free(LogPipe *s);
void afsocket_dd_connected_with_fd(gpointer self, gint fd, GSockAddr *saddr);


void afsocket_dd_save_connection(AFSocketDestDriver *self, AFSocketDestKeptAliveConnection *c);
gboolean afsocket_dd_should_restore_connection_method(AFSocketDestDriver *self, AFSocketDestKeptAliveConnection *c);
void afsocket_dd_restore_connection_method(AFSocketDestDriver *self, AFSocketDestKeptAliveConnection *item);

void afsocket_kept_alive_connection_init_instance(AFSocketDestKeptAliveConnection *s,
                                                  const gchar *transport, const gchar *proto,
                                                  GSockAddr *dest_addr, LogWriter *writer);

void afsocket_kept_alive_connection_free_method(AFSocketDestKeptAliveConnection *s);

static inline void
afsocket_kept_alive_connection_free(AFSocketDestKeptAliveConnection *self)
{
  self->free_fn(self);
  g_free(self);
}

#endif
