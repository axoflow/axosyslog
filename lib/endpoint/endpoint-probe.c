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

#include "endpoint/endpoint-probe.h"

GQuark
log_dest_endpoint_probe_error_quark(void)
{
  return g_quark_from_static_string("log-dest-endpoint-probe-error-quark");
}

/* LogDestEndpointProbe */

static void
log_dest_endpoint_probe_free_method(LogDestEndpointProbe *self)
{
}

void
log_dest_endpoint_probe_init_instance(LogDestEndpointProbe *self, LogDestEndpoint *endpoint)
{
  self->endpoint = endpoint;
  self->free_fn = log_dest_endpoint_probe_free_method;
}

void
log_dest_endpoint_probe_free(LogDestEndpointProbe *self)
{
  if (!self)
    return;

  self->free_fn(self);
  g_free(self);
}

/* LogDestEndpointProbeOptions */

static void
log_dest_endpoint_probe_options_format_method(LogDestEndpointProbeOptions *self, GString *result)
{
  g_string_append_printf(result, "%s()", self->name);
}

static void
log_dest_endpoint_probe_options_free_method(LogDestEndpointProbeOptions *self)
{
}

void
log_dest_endpoint_probe_options_init_instance(LogDestEndpointProbeOptions *self, const gchar *name)
{
  self->name = name;
  self->format = log_dest_endpoint_probe_options_format_method;
  self->free_fn = log_dest_endpoint_probe_options_free_method;
}

LogDestEndpointProbe *
log_dest_endpoint_probe_options_new_probe(LogDestEndpointProbeOptions *self, struct _LogDestDriver *driver,
                                          LogDestEndpoint *endpoint, GError **error)
{
  return self->new_probe(self, driver, endpoint, error);
}

void
log_dest_endpoint_probe_options_format(LogDestEndpointProbeOptions *self, GString *result)
{
  self->format(self, result);
}

void
log_dest_endpoint_probe_options_free(LogDestEndpointProbeOptions *self)
{
  if (!self)
    return;

  self->free_fn(self);
  g_free(self);
}
