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

#ifndef ENDPOINT_PROBE_H_INCLUDED
#define ENDPOINT_PROBE_H_INCLUDED

#include "syslog-ng.h"
#include "endpoint/endpoint.h"

struct _LogDestDriver;

/*
 * Probes check an endpoint for health-check(), independently of the
 * traffic.  The health-check module schedules them, while the probes
 * themselves may come from any module: the health-check module offers
 * tcp-connect(), and drivers offer probes speaking their own protocol
 * (e.g. an HTTP request), registered as plugins of the health-check-probe
 * context.
 *
 * Parsing a probe in the configuration results in its options
 * (LogDestEndpointProbeOptions), which create a probe instance
 * (LogDestEndpointProbe) for each endpoint, once the destination is
 * initialized.  This is where probes can use the settings of the
 * destination (e.g. TLS options) or refuse to work with it.
 */

typedef struct _LogDestEndpointProbe LogDestEndpointProbe;
typedef struct _LogDestEndpointProbeOptions LogDestEndpointProbeOptions;

/* @error is NULL on success */
typedef void (*LogDestEndpointProbeDoneFunc)(gboolean success, const gchar *error, gpointer user_data);

struct _LogDestEndpointProbe
{
  LogDestEndpoint *endpoint;

  /* starts probing the endpoint, @done must be called in the main thread,
   * once, unless cancel() is called first.  @timeout (in seconds) is
   * enforced by the caller, using cancel(), probes may use it to give up
   * waiting in time. */
  void (*start)(LogDestEndpointProbe *self, gint timeout, LogDestEndpointProbeDoneFunc done, gpointer user_data);
  void (*cancel)(LogDestEndpointProbe *self);
  /* frees the probe, see log_dest_endpoint_probe_free_method() */
  void (*free_fn)(LogDestEndpointProbe *self);
};

struct _LogDestEndpointProbeOptions
{
  /* the name of the probe in the configuration, e.g. "tcp-connect" */
  const gchar *name;

  /* returns NULL and sets @error if the probe cannot check @endpoint of @driver */
  LogDestEndpointProbe *(*new_probe)(LogDestEndpointProbeOptions *self, struct _LogDestDriver *driver,
                                     LogDestEndpoint *endpoint, GError **error);
  /* appends the probe as configured, e.g. tcp-connect() */
  void (*format)(LogDestEndpointProbeOptions *self, GString *result);
  void (*free_fn)(LogDestEndpointProbeOptions *self);
};

#define LOG_DEST_ENDPOINT_PROBE_ERROR (log_dest_endpoint_probe_error_quark())
GQuark log_dest_endpoint_probe_error_quark(void);

/* NOTE: these run in the main thread */
static inline void
log_dest_endpoint_probe_start(LogDestEndpointProbe *self, gint timeout, LogDestEndpointProbeDoneFunc done,
                              gpointer user_data)
{
  self->start(self, timeout, done, user_data);
}

static inline void
log_dest_endpoint_probe_cancel(LogDestEndpointProbe *self)
{
  self->cancel(self);
}

void log_dest_endpoint_probe_init_instance(LogDestEndpointProbe *self, LogDestEndpoint *endpoint);
void log_dest_endpoint_probe_free_method(LogDestEndpointProbe *self);
void log_dest_endpoint_probe_free(LogDestEndpointProbe *self);

void log_dest_endpoint_probe_options_init_instance(LogDestEndpointProbeOptions *self, const gchar *name);
LogDestEndpointProbe *log_dest_endpoint_probe_options_new_probe(LogDestEndpointProbeOptions *self,
    struct _LogDestDriver *driver, LogDestEndpoint *endpoint, GError **error);
void log_dest_endpoint_probe_options_format(LogDestEndpointProbeOptions *self, GString *result);
void log_dest_endpoint_probe_options_free(LogDestEndpointProbeOptions *self);

#endif
