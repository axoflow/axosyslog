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

#ifndef GRPC_HEALTH_PROBE_H_INCLUDED
#define GRPC_HEALTH_PROBE_H_INCLUDED

#include "syslog-ng.h"

#include "compat/cpp-start.h"
#include "driver.h"
#include "endpoint/endpoint-probe.h"

/*
 * grpc-health(): the health-check() probe of gRPC based destinations,
 * calling the standard grpc.health.v1.Health/Check method on url(), using
 * the credentials and channel settings of the destination:
 *
 *   opentelemetry(url("otel:4317") health-check(grpc-health(service("collector"))));
 *
 * The endpoint is up if the service is SERVING.  A server without the
 * health service (UNIMPLEMENTED) counts as up too, as it answered.
 */
LogDestEndpointProbeOptions *grpc_health_probe_options_new(void);
void grpc_health_probe_options_set_service(LogDestEndpointProbeOptions *s, const gchar *service);

/* the default probe of gRPC based destinations */
LogDestEndpointProbeOptions *grpc_dd_new_default_probe_options(LogDestDriver *s);

#include "compat/cpp-end.h"

#endif
