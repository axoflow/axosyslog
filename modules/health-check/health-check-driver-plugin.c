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

#include "health-check-driver-plugin.h"
#include "tcp-connect-probe.h"
#include "messages.h"

struct _HealthCheckDriverPlugin
{
  LogDriverPlugin super;
  LogDestEndpointHealthCheckOptions options;

  /* the probe in use while initialized, unless configured: the default of the driver or tcp-connect() */
  LogDestEndpointProbeOptions *default_probe;

  /* LogDestEndpointHealthCheck instances, one for each endpoint of the driver */
  GPtrArray *health_checks;
};

typedef struct _StartHealthCheckArgs
{
  HealthCheckDriverPlugin *self;
  LogDestDriver *driver;
  LogDestEndpointProbeOptions *probe_options;
} StartHealthCheckArgs;

static gboolean
_start_health_check(LogDestEndpoint *endpoint, gpointer user_data)
{
  StartHealthCheckArgs *args = (StartHealthCheckArgs *) user_data;
  GError *error = NULL;

  LogDestEndpointProbe *probe = log_dest_endpoint_probe_options_new_probe(args->probe_options, args->driver,
                                endpoint, &error);
  if (!probe)
    {
      msg_error("Error initializing health-check()",
                evt_tag_str("error", error->message),
                evt_tag_str("hint", args->self->options.probe ? "" : "configure a probe in health-check()"),
                log_pipe_location_tag(&args->driver->super.super));
      g_clear_error(&error);
      return FALSE;
    }

  LogDestEndpointHealthCheck *health_check =
    log_dest_endpoint_health_check_start(&args->self->options, args->probe_options, probe,
                                         args->driver->super.id);
  if (!health_check)
    return FALSE;

  g_ptr_array_add(args->self->health_checks, health_check);
  return TRUE;
}

static void
_stop_health_checks(HealthCheckDriverPlugin *self)
{
  for (guint i = 0; i < self->health_checks->len; i++)
    log_dest_endpoint_health_check_stop(g_ptr_array_index(self->health_checks, i));
  g_ptr_array_set_size(self->health_checks, 0);

  log_dest_endpoint_probe_options_free(self->default_probe);
  self->default_probe = NULL;
}

static LogDestEndpointProbeOptions *
_select_probe(HealthCheckDriverPlugin *self, LogDestDriver *driver)
{
  if (self->options.probe)
    return self->options.probe;

  self->default_probe = log_dest_driver_new_default_probe_options(driver);
  if (!self->default_probe)
    self->default_probe = tcp_connect_probe_options_new();
  return self->default_probe;
}

static gboolean
_attach(LogDriverPlugin *s, LogDriver *d)
{
  return TRUE;
}

/* the driver acquired its endpoints in its init() */
static gboolean
_init(LogDriverPlugin *s, LogDriver *d)
{
  HealthCheckDriverPlugin *self = (HealthCheckDriverPlugin *) s;
  LogDestDriver *driver = (LogDestDriver *) d;
  StartHealthCheckArgs args = { .self = self, .driver = driver, .probe_options = _select_probe(self, driver) };

  if (!log_dest_driver_foreach_endpoint(driver, _start_health_check, &args))
    {
      _stop_health_checks(self);
      return FALSE;
    }

  if (self->health_checks->len == 0)
    {
      msg_error("Error initializing health-check(): the destination has no endpoint to check, "
                "health-check() needs a destination with a fixed address, e.g. network() or "
                "http() with a single, non-templated url()",
                log_pipe_location_tag(&d->super));
      _stop_health_checks(self);
      return FALSE;
    }
  return TRUE;
}

static void
_deinit(LogDriverPlugin *s, LogDriver *d)
{
  _stop_health_checks((HealthCheckDriverPlugin *) s);
}

static void
_free(LogDriverPlugin *s)
{
  HealthCheckDriverPlugin *self = (HealthCheckDriverPlugin *) s;

  g_assert(self->health_checks->len == 0);
  g_ptr_array_free(self->health_checks, TRUE);
  log_dest_endpoint_health_check_options_destroy(&self->options);
  log_driver_plugin_free_method(s);
}

LogDestEndpointHealthCheckOptions *
health_check_driver_plugin_get_options(HealthCheckDriverPlugin *self)
{
  return &self->options;
}

HealthCheckDriverPlugin *
health_check_driver_plugin_new(void)
{
  HealthCheckDriverPlugin *self = g_new0(HealthCheckDriverPlugin, 1);

  log_driver_plugin_init_instance(&self->super, HEALTH_CHECK_PLUGIN_NAME);
  self->super.attach = _attach;
  self->super.init = _init;
  self->super.deinit = _deinit;
  self->super.free_fn = _free;
  log_dest_endpoint_health_check_options_defaults(&self->options);
  self->health_checks = g_ptr_array_new();
  return self;
}
