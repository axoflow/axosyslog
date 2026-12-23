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

#include "afmongodb-health-check-probe.h"
#include "afmongodb-private.h"
#include "endpoint/endpoint-threaded-probe.h"

typedef struct _MongoDBPingProbe
{
  LogDestEndpointThreadedProbe super;
  /* copied, the thread of the probe may outlive the destination */
  mongoc_uri_t *uri;
  mongoc_client_t *client;
} MongoDBPingProbe;

/* runs in the thread of the probe, which owns the client */
static gboolean
_run(LogDestEndpointThreadedProbe *s, gint timeout, gchar **error)
{
  MongoDBPingProbe *self = (MongoDBPingProbe *) s;

  if (!self->client)
    {
      mongoc_uri_set_option_as_int32(self->uri, MONGOC_URI_SERVERSELECTIONTIMEOUTMS, timeout * 1000);
      mongoc_uri_set_option_as_int32(self->uri, MONGOC_URI_CONNECTTIMEOUTMS, timeout * 1000);
      self->client = mongoc_client_new_from_uri(self->uri);
      if (!self->client)
        {
          *error = g_strdup("cannot create a MongoDB client");
          return FALSE;
        }
    }

  bson_t *cmd = BCON_NEW("ping", BCON_INT32(1));
  bson_t reply;
  bson_error_t bson_error;
  gboolean ok = mongoc_client_command_simple(self->client, "admin", cmd, NULL, &reply, &bson_error);
  bson_destroy(&reply);
  bson_destroy(cmd);

  if (!ok)
    *error = g_strdup(bson_error.message);
  return ok;
}

static void
_destroy(LogDestEndpointThreadedProbe *s)
{
  MongoDBPingProbe *self = (MongoDBPingProbe *) s;

  if (self->client)
    mongoc_client_destroy(self->client);
  mongoc_uri_destroy(self->uri);
}

/* only mongodb() creates these options, so the driver is a mongodb() one */
static LogDestEndpointProbe *
_new_probe(LogDestEndpointProbeOptions *s, LogDestDriver *driver, LogDestEndpoint *endpoint, GError **error)
{
  MongoDBDestDriver *mongodb = (MongoDBDestDriver *) driver;

  MongoDBPingProbe *self = g_new0(MongoDBPingProbe, 1);
  log_dest_endpoint_threaded_probe_init_instance(&self->super, endpoint);
  self->super.run = _run;
  self->super.destroy = _destroy;
  self->uri = mongoc_uri_copy(mongodb->uri_obj);
  log_dest_endpoint_threaded_probe_start_thread(&self->super);
  return &self->super.super;
}

LogDestEndpointProbeOptions *
afmongodb_dd_new_default_probe_options(LogDestDriver *s)
{
  LogDestEndpointProbeOptions *self = g_new0(LogDestEndpointProbeOptions, 1);

  log_dest_endpoint_probe_options_init_instance(self, "mongodb-ping");
  self->new_probe = _new_probe;
  return self;
}
