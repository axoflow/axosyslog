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
