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

#ifndef HEALTH_CHECK_H_INCLUDED
#define HEALTH_CHECK_H_INCLUDED

#include "syslog-ng.h"
#include "endpoint/endpoint.h"
#include "endpoint/endpoint-probe.h"

/*
 * health-check() of a destination: probes the endpoints of the destination
 * periodically, independently of the traffic, e.g.
 *
 *   network("10.0.0.1" port(514) health-check(tcp-connect() interval(5)));
 *
 * In liveness mode (the default) the probes decide whether the endpoint
 * is reachable, overriding what the destinations sending to it observe:
 * a server that accepts no connections is unreachable even while an older
 * connection still seems to be alive.  In recovery mode the endpoint is
 * only probed while it is unreachable, and a successful probe makes the
 * destinations reconnect right away, instead of at their time-reopen().
 *
 * The probe itself is pluggable, see endpoint/endpoint-probe.h.  An
 * endpoint can only have one health check, even if several destinations
 * send to it.
 */

typedef enum
{
  LDE_HEALTH_CHECK_LIVENESS,
  LDE_HEALTH_CHECK_RECOVERY,
} LogDestEndpointHealthCheckMode;

typedef struct _LogDestEndpointHealthCheckOptions
{
  /* NULL: the default probe of the destination, see health-check-driver-plugin.c */
  LogDestEndpointProbeOptions *probe;
  LogDestEndpointHealthCheckMode mode;
  gint interval;
  gint timeout;
  gint rise;
  gint fall;
} LogDestEndpointHealthCheckOptions;

typedef struct _LogDestEndpointHealthCheck LogDestEndpointHealthCheck;

void log_dest_endpoint_health_check_options_defaults(LogDestEndpointHealthCheckOptions *self);
void log_dest_endpoint_health_check_options_destroy(LogDestEndpointHealthCheckOptions *self);
gboolean log_dest_endpoint_health_check_options_set_mode(LogDestEndpointHealthCheckOptions *self, const gchar *mode);
gboolean log_dest_endpoint_health_check_options_validate(LogDestEndpointHealthCheckOptions *self, GError **error);
void log_dest_endpoint_health_check_options_format(LogDestEndpointHealthCheckOptions *self,
                                                   LogDestEndpointProbeOptions *probe, GString *result);

/* NOTE: these run in the main thread.  The health check takes over @probe,
 * which it describes using @probe_options. */
LogDestEndpointHealthCheck *log_dest_endpoint_health_check_start(LogDestEndpointHealthCheckOptions *options,
    LogDestEndpointProbeOptions *probe_options,
    LogDestEndpointProbe *probe, const gchar *owner);
void log_dest_endpoint_health_check_stop(LogDestEndpointHealthCheck *self);

#endif
