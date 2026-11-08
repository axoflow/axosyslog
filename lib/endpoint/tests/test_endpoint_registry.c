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

#include "endpoint/endpoint-registry.h"
#include "apphook.h"
#include "libtest/persist_lib.h"
#include "driver.h"
#include "cfg.h"

static void
_assert_key(LogDestEndpoint *endpoint, const gchar *expected_key)
{
  cr_assert_not_null(endpoint);
  cr_assert_str_eq(log_dest_endpoint_get_key(endpoint), expected_key);
  log_dest_endpoint_registry_release(endpoint);
}

static void
_assert_url_key(const gchar *url, const gchar *expected_key)
{
  _assert_key(log_dest_endpoint_registry_acquire_url(url), expected_key);
}

Test(endpoint_registry, key_is_normalized)
{
  _assert_key(log_dest_endpoint_registry_acquire("TCP", "Host.Example:514"), "tcp://host.example:514");
  _assert_key(log_dest_endpoint_registry_acquire("unix-stream", "/Run/Socket"), "unix-stream:///Run/Socket");
  _assert_key(log_dest_endpoint_registry_acquire("unix-stream", "LocalHost.afunix:/Run/Socket"),
              "unix-stream://localhost.afunix:/Run/Socket");
}

Test(endpoint_registry, url_key_is_its_scheme_and_authority)
{
  _assert_url_key("https://User:Pass@Loki.Example/loki/api/v1/push?x=1", "https://loki.example:443");
  _assert_url_key("http://collector:8080/", "http://collector:8080");
  _assert_url_key("http://collector#frag", "http://collector:80");
  _assert_url_key("http://[::1]:8080/path", "http://[::1]:8080");
  _assert_url_key("http://[::1]/path", "http://[::1]:80");
  _assert_url_key("grpc://otel:4317", "grpc://otel:4317");
  _assert_url_key("grpc://otel", "grpc://otel");

  cr_assert_null(log_dest_endpoint_registry_acquire_url("collector:8080"));
  cr_assert_null(log_dest_endpoint_registry_acquire_url("://collector"));
  cr_assert_null(log_dest_endpoint_registry_acquire_url("http:///path"));
}

Test(endpoint_registry, drivers_targeting_the_same_endpoint_share_it)
{
  LogDestEndpoint *a = log_dest_endpoint_registry_acquire("tcp", "host:514");
  LogDestEndpoint *b = log_dest_endpoint_registry_acquire("TCP", "HOST:514");
  LogDestEndpoint *other_transport = log_dest_endpoint_registry_acquire("udp", "host:514");
  LogDestEndpoint *from_url = log_dest_endpoint_registry_acquire_url("http://host/a");
  LogDestEndpoint *from_url_other_path = log_dest_endpoint_registry_acquire_url("http://host:80/b");

  cr_assert_eq(a, b);
  cr_assert_neq(a, other_transport);
  cr_assert_eq(from_url, from_url_other_path);

  log_dest_endpoint_registry_release(a);
  log_dest_endpoint_registry_release(b);
  log_dest_endpoint_registry_release(other_transport);
  log_dest_endpoint_registry_release(from_url);
  log_dest_endpoint_registry_release(from_url_other_path);
}

Test(endpoint_registry, an_admin_override_survives_releasing_the_endpoint)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_acquire("tcp", "host:514");
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_DISABLED);
  log_dest_endpoint_registry_release(endpoint);

  /* e.g. a config reload: the new driver gets the same, still disabled endpoint */
  endpoint = log_dest_endpoint_registry_acquire("tcp", "host:514");
  cr_assert_eq(log_dest_endpoint_get_admin_state(endpoint), LDE_ADMIN_DISABLED);
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));

  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_AUTO);
  log_dest_endpoint_registry_release(endpoint);
}

Test(endpoint_registry, an_endpoint_nobody_holds_is_forgotten)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_acquire("tcp", "host:514");
  LogDestEndpointReporter a;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_failed(&a, "connection refused");
  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_registry_release(endpoint);

  endpoint = log_dest_endpoint_registry_acquire("tcp", "host:514");
  cr_assert_eq(log_dest_endpoint_get_observed_state(endpoint), LDE_OBSERVED_UNKNOWN);
  cr_assert(log_dest_endpoint_is_reachable(endpoint));
  log_dest_endpoint_registry_release(endpoint);
}

Test(endpoint_registry, lookup_finds_existing_endpoints_by_their_key)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_acquire("tcp", "host:514");

  LogDestEndpoint *found = log_dest_endpoint_registry_lookup("TCP://Host:514");
  cr_assert_eq(found, endpoint);
  log_dest_endpoint_registry_release(found);

  cr_assert_null(log_dest_endpoint_registry_lookup("udp://host:514"));
  cr_assert_null(log_dest_endpoint_registry_lookup("host:514"));
  cr_assert_null(log_dest_endpoint_registry_lookup("tcp://"));

  log_dest_endpoint_registry_release(endpoint);
}

Test(endpoint_registry, an_endpoint_kept_for_its_admin_override_is_forgotten_once_enabled)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_acquire("tcp", "host:514");
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_DISABLED);
  log_dest_endpoint_registry_release(endpoint);

  /* syslog-ng-ctl endpoint enable */
  endpoint = log_dest_endpoint_registry_lookup("tcp://host:514");
  cr_assert_not_null(endpoint);
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_AUTO);
  log_dest_endpoint_registry_release(endpoint);

  cr_assert_null(log_dest_endpoint_registry_lookup("tcp://host:514"));
}

static void
_collect_key(LogDestEndpoint *endpoint, gpointer user_data)
{
  GString *keys = user_data;

  g_string_append_printf(keys, "%s;", log_dest_endpoint_get_key(endpoint));
}

Test(endpoint_registry, foreach_walks_the_endpoints_in_the_order_of_their_keys)
{
  LogDestEndpoint *endpoints[] =
  {
    log_dest_endpoint_registry_acquire("udp", "b:514"),
    log_dest_endpoint_registry_acquire("tcp", "b:514"),
    log_dest_endpoint_registry_acquire("tcp", "a:514"),
  };
  GString *keys = g_string_new("");

  log_dest_endpoint_registry_foreach(_collect_key, keys);
  cr_assert_str_eq(keys->str, "tcp://a:514;tcp://b:514;udp://b:514;");

  g_string_free(keys, TRUE);
  for (gint i = 0; i < G_N_ELEMENTS(endpoints); i++)
    log_dest_endpoint_registry_release(endpoints[i]);
}

static void
_set_admin_state_and_save(PersistState *state, const gchar *transport, const gchar *address,
                          LogDestEndpointAdminState admin_state)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_acquire(transport, address);
  log_dest_endpoint_set_admin_state(endpoint, admin_state);
  log_dest_endpoint_registry_save_admin_state(state, endpoint);
  log_dest_endpoint_registry_release(endpoint);
}

/* what a restart does to the in-memory registry */
static void
_forget_admin_state(const gchar *key)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_lookup(key);
  cr_assert_not_null(endpoint, "%s is not in the registry", key);
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_AUTO);
  log_dest_endpoint_registry_release(endpoint);
  cr_assert_null(log_dest_endpoint_registry_lookup(key));
}

static LogDestEndpointAdminState
_lookup_admin_state(const gchar *key)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_registry_lookup(key);
  cr_assert_not_null(endpoint, "%s was not restored", key);
  LogDestEndpointAdminState admin_state = log_dest_endpoint_get_admin_state(endpoint);
  log_dest_endpoint_registry_release(endpoint);
  return admin_state;
}

Test(endpoint_registry, admin_overrides_survive_restarts)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_endpoint_registry_admin_state.persist");

  _set_admin_state_and_save(state, "tcp", "disabled:514", LDE_ADMIN_DISABLED);
  _set_admin_state_and_save(state, "tcp", "forced:514", LDE_ADMIN_FORCED_UP);
  _set_admin_state_and_save(state, "tcp", "enabled-again:514", LDE_ADMIN_DISABLED);
  _set_admin_state_and_save(state, "tcp", "enabled-again:514", LDE_ADMIN_AUTO);

  for (gint restart = 0; restart < 2; restart++)
    {
      state = restart_persist_state(state);
      _forget_admin_state("tcp://disabled:514");
      _forget_admin_state("tcp://forced:514");

      log_dest_endpoint_registry_restore_admin_states(state);
      cr_assert_eq(_lookup_admin_state("tcp://disabled:514"), LDE_ADMIN_DISABLED);
      cr_assert_eq(_lookup_admin_state("tcp://forced:514"), LDE_ADMIN_FORCED_UP);
      cr_assert_null(log_dest_endpoint_registry_lookup("tcp://enabled-again:514"));
    }

  _set_admin_state_and_save(state, "tcp", "disabled:514", LDE_ADMIN_AUTO);
  _set_admin_state_and_save(state, "tcp", "forced:514", LDE_ADMIN_AUTO);
  state = restart_persist_state(state);
  log_dest_endpoint_registry_restore_admin_states(state);
  cr_assert_null(log_dest_endpoint_registry_lookup("tcp://disabled:514"));

  cancel_and_destroy_persist_state(state);
}

static gboolean
_collect_driver_endpoint_key(LogDestEndpoint *endpoint, gpointer user_data)
{
  GString *keys = (GString *) user_data;

  g_string_append_printf(keys, "%s;", log_dest_endpoint_get_key(endpoint));
  return TRUE;
}

static gchar *
_format_driver_endpoints(LogDestDriver *dd)
{
  GString *keys = g_string_new("");
  log_dest_driver_foreach_endpoint(dd, _collect_driver_endpoint_key, keys);
  return g_string_free(keys, FALSE);
}

Test(endpoint_registry, destination_drivers_list_the_endpoints_they_acquired)
{
  GlobalConfig *cfg = cfg_new_snippet();
  LogDestDriver *dd = g_new0(LogDestDriver, 1);
  log_dest_driver_init_instance(dd, cfg);
  dd->super.super.free_fn = log_dest_driver_free;

  /* e.g. two workers sending to the same url */
  LogDestEndpoint *a1 = log_dest_driver_acquire_endpoint_url(dd, "http://collector:8080/a");
  LogDestEndpoint *a2 = log_dest_driver_acquire_endpoint_url(dd, "http://collector:8080/b");
  LogDestEndpoint *b = log_dest_driver_acquire_endpoint(dd, "tcp", "fallback:514");
  cr_assert_eq(a1, a2);

  gchar *keys = _format_driver_endpoints(dd);
  cr_assert_str_eq(keys, "http://collector:8080;tcp://fallback:514;");
  g_free(keys);

  log_dest_driver_release_endpoint(dd, a1);
  keys = _format_driver_endpoints(dd);
  cr_assert_str_eq(keys, "http://collector:8080;tcp://fallback:514;");
  g_free(keys);

  log_dest_driver_release_endpoint(dd, b);
  keys = _format_driver_endpoints(dd);
  cr_assert_str_eq(keys, "http://collector:8080;");
  g_free(keys);

  /* the driver releases what is left when freed */
  log_pipe_unref(&dd->super.super);
  cr_assert_null(log_dest_endpoint_registry_lookup("http://collector:8080"));
  cfg_free(cfg);
}

static void
setup(void)
{
  app_startup();
}

static void
teardown(void)
{
  app_shutdown();
}

TestSuite(endpoint_registry, .init = setup, .fini = teardown);
