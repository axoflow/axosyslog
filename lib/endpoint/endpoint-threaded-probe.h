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

#ifndef ENDPOINT_THREADED_PROBE_H_INCLUDED
#define ENDPOINT_THREADED_PROBE_H_INCLUDED

#include "endpoint/endpoint-probe.h"

/*
 * A probe using a blocking client library (e.g. curl or gRPC): each probe
 * has a thread of its own, running the requests and reporting the results
 * to the main loop.
 *
 * The thread may outlive the probe: when the probe is freed during a
 * request, the thread finishes the request, drops the result, frees the
 * probe and exits.  So run() must not use anything owned by others (e.g.
 * the options of the probe or the destination), copy what it needs when
 * the probe is created.
 */
typedef struct _LogDestEndpointThreadedProbe LogDestEndpointThreadedProbe;
typedef struct _LogDestEndpointThreadedProbeState LogDestEndpointThreadedProbeState;

struct _LogDestEndpointThreadedProbe
{
  LogDestEndpointProbe super;

  /* runs in the thread of the probe, may block up to @timeout seconds,
   * returns FALSE with a newly allocated @error on failure */
  gboolean (*run)(LogDestEndpointThreadedProbe *self, gint timeout, gchar **error);

  /* frees the state of the subclass, may run in the thread of the probe */
  void (*destroy)(LogDestEndpointThreadedProbe *self);

  LogDestEndpointThreadedProbeState *state;
};

void log_dest_endpoint_threaded_probe_init_instance(LogDestEndpointThreadedProbe *self, LogDestEndpoint *endpoint);

/* starts the thread, call once the subclass is set up */
void log_dest_endpoint_threaded_probe_start_thread(LogDestEndpointThreadedProbe *self);

#endif
