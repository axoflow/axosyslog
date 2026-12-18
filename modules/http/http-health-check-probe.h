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

#ifndef HTTP_HEALTH_CHECK_PROBE_H_INCLUDED
#define HTTP_HEALTH_CHECK_PROBE_H_INCLUDED

#include "endpoint/endpoint-probe.h"
#include "driver.h"

/*
 * http-request(): the health-check() probe of http() destinations, sending
 * a request (GET by default) to the endpoint (the scheme and authority of
 * the url()), using the TLS, authentication and proxy settings of the
 * destination:
 *
 *   health-check(http-request(method("POST") path("/ready") body("{}") expect(200 204)))
 *
 * Any HTTP response means the endpoint is up (e.g. a push endpoint
 * answering 405 to a GET is alive), unless expect() lists the accepted
 * status codes.
 */
LogDestEndpointProbeOptions *http_request_probe_options_new(void);
gboolean http_request_probe_options_set_method(LogDestEndpointProbeOptions *s, const gchar *method);
void http_request_probe_options_set_path(LogDestEndpointProbeOptions *s, const gchar *path);
void http_request_probe_options_set_body(LogDestEndpointProbeOptions *s, const gchar *body);
void http_request_probe_options_add_expected_status(LogDestEndpointProbeOptions *s, glong status);
gboolean http_request_probe_options_validate(LogDestEndpointProbeOptions *s, GError **error);

/* the default probe of http() */
LogDestEndpointProbeOptions *http_dd_new_default_probe_options(LogDestDriver *s);

#endif
