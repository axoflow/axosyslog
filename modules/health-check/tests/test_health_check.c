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

#include <criterion/criterion.h>
#include <string.h>
#include <iv.h>

#include "health-check.h"
#include "health-check-driver-plugin.h"
#include "tcp-connect-probe.h"
#include "endpoint/endpoint-registry.h"
#include "mainloop.h"
#include "cfg.h"
#include "apphook.h"

static void
_assert_invalid(LogDestEndpointHealthCheckOptions *options, const gchar *expected_message)
{
  GError *error = NULL;

  cr_assert_not(log_dest_endpoint_health_check_options_validate(options, &error));
  cr_assert(strstr(error->message, expected_message), "unexpected error: %s", error->message);
  g_clear_error(&error);
}

Test(health_check, defaults)
{
  LogDestEndpointHealthCheckOptions options;
  log_dest_endpoint_health_check_options_defaults(&options);
  LogDestEndpointProbeOptions *probe = tcp_connect_probe_options_new();

  GString *formatted = g_string_new("");
  log_dest_endpoint_health_check_options_format(&options, probe, formatted);
  cr_assert_str_eq(formatted->str, "tcp-connect() mode(liveness) interval(5) timeout(2) rise(2) fall(3)");
  g_string_free(formatted, TRUE);

  /* the probe is optional, the destination supplies a default */
  cr_assert(log_dest_endpoint_health_check_options_validate(&options, NULL));
  log_dest_endpoint_probe_options_free(probe);
}

Test(health_check, mode)
{
  LogDestEndpointHealthCheckOptions options;
  log_dest_endpoint_health_check_options_defaults(&options);

  cr_assert(log_dest_endpoint_health_check_options_set_mode(&options, "recovery"));
  cr_assert_eq(options.mode, LDE_HEALTH_CHECK_RECOVERY);
  cr_assert(log_dest_endpoint_health_check_options_set_mode(&options, "liveness"));
  cr_assert_eq(options.mode, LDE_HEALTH_CHECK_LIVENESS);
  cr_assert_not(log_dest_endpoint_health_check_options_set_mode(&options, "always"));
}

Test(health_check, invalid_options)
{
  LogDestEndpointHealthCheckOptions options;
  log_dest_endpoint_health_check_options_defaults(&options);

  options.interval = 1;
  options.timeout = 2;
  _assert_invalid(&options, "must not be longer than its interval()");
}

/* the driver plugin */

static GlobalConfig *cfg;

/* a probe standing in for one speaking the protocol of a driver */
static gint driver_probes_created;

static LogDestEndpointProbe *
_new_driver_probe(LogDestEndpointProbeOptions *s, struct _LogDestDriver *driver, LogDestEndpoint *endpoint,
                  GError **error)
{
  LogDestEndpointProbe *probe = g_new0(LogDestEndpointProbe, 1);
  log_dest_endpoint_probe_init_instance(probe, endpoint);
  driver_probes_created++;
  return probe;
}

static LogDestEndpointProbeOptions *
_new_default_probe_options(LogDestDriver *s)
{
  LogDestEndpointProbeOptions *options = g_new0(LogDestEndpointProbeOptions, 1);

  log_dest_endpoint_probe_options_init_instance(options, "driver-probe");
  options->new_probe = _new_driver_probe;
  return options;
}

static LogDestDriver *
_driver_new_with_probe(const gchar *id, LogDestEndpointProbeOptions *probe)
{
  LogDestDriver *self = g_new0(LogDestDriver, 1);

  log_dest_driver_init_instance(self, cfg);
  self->super.super.free_fn = log_dest_driver_free;
  self->super.group = g_strdup("d_test");
  self->super.id = g_strdup(id);

  HealthCheckDriverPlugin *plugin = health_check_driver_plugin_new();
  health_check_driver_plugin_get_options(plugin)->probe = probe;
  log_driver_add_plugin(&self->super, (LogDriverPlugin *) plugin);
  return self;
}

static LogDestDriver *
_driver_new(const gchar *id)
{
  return _driver_new_with_probe(id, tcp_connect_probe_options_new());
}

static gchar *
_get_health_check_description(const gchar *key)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_lookup(key);
  cr_assert_not_null(endpoint, "endpoint %s not found", key);

  LogDestEndpointStatus status;
  log_dest_endpoint_get_status(endpoint, &status);
  gchar *description = g_strdup(status.health_check_description);
  log_dest_endpoint_status_clear(&status);
  log_dest_endpoint_registry_release(endpoint);
  return description;
}

static void
_assert_health_check_description(const gchar *key, const gchar *expected_prefix)
{
  gchar *description = _get_health_check_description(key);
  cr_assert(g_str_has_prefix(description, expected_prefix), "unexpected health check: %s", description);
  g_free(description);
}

static gchar *
_get_health_check_owner(const gchar *key)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_lookup(key);
  cr_assert_not_null(endpoint, "endpoint %s not found", key);

  LogDestEndpointStatus status;
  log_dest_endpoint_get_status(endpoint, &status);
  gchar *owner = g_strdup(status.health_check_owner);
  log_dest_endpoint_status_clear(&status);
  log_dest_endpoint_registry_release(endpoint);
  return owner;
}

static void
_assert_health_check_owner(const gchar *key, const gchar *expected_owner)
{
  gchar *owner = _get_health_check_owner(key);
  if (expected_owner)
    cr_assert_str_eq(owner, expected_owner);
  else
    cr_assert_null(owner);
  g_free(owner);
}

/* stands in for the driver acquiring its endpoints in its own init() */
static void
_acquire_transport(LogDestDriver *dd, const gchar *transport, const gchar *address)
{
  cr_assert_not_null(log_dest_driver_acquire_endpoint(dd, transport, address));
}

static void
_acquire(LogDestDriver *dd, const gchar *address)
{
  _acquire_transport(dd, "tcp", address);
}

Test(health_check, each_endpoint_of_the_driver_gets_a_health_check)
{
  LogDestDriver *dd = _driver_new("d_network#0");
  _acquire(dd, "primary:514");
  _acquire(dd, "primary:514");
  _acquire(dd, "secondary:514");

  cr_assert(log_pipe_init(&dd->super.super));
  _assert_health_check_owner("tcp://primary:514", "d_network#0");
  _assert_health_check_owner("tcp://secondary:514", "d_network#0");

  cr_assert(log_pipe_deinit(&dd->super.super));
  _assert_health_check_owner("tcp://primary:514", NULL);
  _assert_health_check_owner("tcp://secondary:514", NULL);

  log_pipe_unref(&dd->super.super);
}

Test(health_check, an_endpoint_checked_by_another_destination_is_an_error)
{
  LogDestDriver *first = _driver_new("d_first#0");
  LogDestDriver *second = _driver_new("d_second#0");
  _acquire(first, "shared:514");
  _acquire(second, "other:514");
  _acquire(second, "shared:514");

  cr_assert(log_pipe_init(&first->super.super));
  cr_assert_not(log_pipe_init(&second->super.super));

  _assert_health_check_owner("tcp://shared:514", "d_first#0");
  /* rolled back */
  _assert_health_check_owner("tcp://other:514", NULL);

  cr_assert(log_pipe_deinit(&first->super.super));
  log_pipe_unref(&first->super.super);
  log_pipe_unref(&second->super.super);
}

Test(health_check, a_destination_without_endpoints_cannot_be_checked)
{
  LogDestDriver *dd = _driver_new("d_templated#0");

  cr_assert_not(log_pipe_init(&dd->super.super));
  log_pipe_unref(&dd->super.super);
}

Test(health_check, without_a_probe_the_default_of_the_driver_is_used)
{
  LogDestDriver *dd = _driver_new_with_probe("d_http#0", NULL);
  dd->new_default_probe_options = _new_default_probe_options;
  _acquire(dd, "collector:8080");

  driver_probes_created = 0;
  cr_assert(log_pipe_init(&dd->super.super));
  cr_assert_eq(driver_probes_created, 1);
  _assert_health_check_description("tcp://collector:8080", "driver-probe() mode(liveness)");

  cr_assert(log_pipe_deinit(&dd->super.super));
  log_pipe_unref(&dd->super.super);
}

Test(health_check, without_a_probe_of_the_driver_tcp_endpoints_get_tcp_connect)
{
  LogDestDriver *dd = _driver_new_with_probe("d_network#0", NULL);
  _acquire_transport(dd, "tls", "server:6514");

  cr_assert(log_pipe_init(&dd->super.super));
  _assert_health_check_description("tls://server:6514", "tcp-connect() mode(liveness)");

  cr_assert(log_pipe_deinit(&dd->super.super));
  log_pipe_unref(&dd->super.super);
}

Test(health_check, tcp_connect_cannot_check_datagram_endpoints)
{
  LogDestDriver *dd = _driver_new_with_probe("d_udp#0", NULL);
  _acquire_transport(dd, "udp", "server:514");

  cr_assert_not(log_pipe_init(&dd->super.super));
  _assert_health_check_owner("udp://server:514", NULL);
  log_pipe_unref(&dd->super.super);
}

/* the scheduler, with a probe that always succeeds right away */

static void
_succeed_right_away(LogDestEndpointProbe *s, gint timeout, LogDestEndpointProbeDoneFunc done, gpointer user_data)
{
  done(TRUE, NULL, user_data);
}

static void
_cancel_nothing(LogDestEndpointProbe *s)
{
}

static LogDestEndpointProbe *
_succeeding_probe_new(LogDestEndpoint *endpoint)
{
  LogDestEndpointProbe *self = g_new0(LogDestEndpointProbe, 1);

  log_dest_endpoint_probe_init_instance(self, endpoint);
  self->start = _succeed_right_away;
  self->cancel = _cancel_nothing;
  return self;
}

static gint wakeups;

static void
_count_wakeup_and_quit(gpointer user_data)
{
  wakeups++;
  iv_quit();
}

static void
_give_up(gpointer user_data)
{
  iv_quit();
}

/* runs the main loop until the destinations are woken up, or for 5 seconds */
static void
_run_until_woken_up(void)
{
  struct iv_timer guard;

  IV_TIMER_INIT(&guard);
  guard.handler = _give_up;
  iv_validate_now();
  guard.expires = iv_now;
  guard.expires.tv_sec += 5;
  iv_timer_register(&guard);

  iv_main();

  if (iv_timer_registered(&guard))
    iv_timer_unregister(&guard);
}

Test(health_check, a_recovery_probe_recovers_the_endpoint_again_after_a_relapse)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter reporter;
  log_dest_endpoint_reporter_init(&reporter, endpoint);
  log_dest_endpoint_reporter_subscribe(&reporter, _count_wakeup_and_quit, NULL);
  wakeups = 0;

  LogDestEndpointHealthCheckOptions options;
  log_dest_endpoint_health_check_options_defaults(&options);
  options.mode = LDE_HEALTH_CHECK_RECOVERY;
  options.interval = 1;
  options.timeout = 1;
  options.rise = 1;
  LogDestEndpointProbeOptions *probe_options = tcp_connect_probe_options_new();

  log_dest_endpoint_reporter_failed(&reporter, "refused");
  LogDestEndpointHealthCheck *health_check =
    log_dest_endpoint_health_check_start(&options, probe_options, _succeeding_probe_new(endpoint), "d_network#0");
  cr_assert_not_null(health_check);

  _run_until_woken_up();
  cr_assert_eq(wakeups, 1);
  cr_assert(log_dest_endpoint_is_reachable(endpoint));

  /* the destinations fail again right away, before the next probe */
  log_dest_endpoint_reporter_failed(&reporter, "refused again");
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));

  _run_until_woken_up();
  cr_assert_eq(wakeups, 2, "the endpoint was not recovered again after the relapse");

  log_dest_endpoint_health_check_stop(health_check);
  log_dest_endpoint_probe_options_free(probe_options);
  log_dest_endpoint_reporter_deinit(&reporter);
  log_dest_endpoint_free(endpoint);
}

static void
setup(void)
{
  app_startup();
  main_thread_handle = get_thread_id();
  cfg = cfg_new_snippet();
}

static void
teardown(void)
{
  cfg_free(cfg);
  app_shutdown();
}

TestSuite(health_check, .init = setup, .fini = teardown);
