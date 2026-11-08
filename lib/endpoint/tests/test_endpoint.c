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

#include "endpoint/endpoint.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"
#include "metrics/metric-names.h"
#include "apphook.h"

static void
_init_sc_key(StatsClusterKey *sc_key, StatsClusterLabel *labels, const gchar *transport, const gchar *address,
             const gchar *name)
{
  labels[0] = stats_cluster_label("transport", transport);
  labels[1] = stats_cluster_label("address", address);
  stats_cluster_single_key_set(sc_key, name, labels, 2);
}

static StatsCounterItem *
_get_counter(LogDestEndpoint *endpoint, const gchar *name)
{
  StatsClusterLabel labels[2];
  StatsClusterKey sc_key;
  _init_sc_key(&sc_key, labels, endpoint->transport, endpoint->address, name);

  stats_lock();
  StatsCounterItem *counter = stats_get_counter(&sc_key, SC_TYPE_SINGLE_VALUE);
  stats_unlock();
  return counter;
}

Test(endpoint, key_is_transport_and_address)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");

  cr_assert_str_eq(log_dest_endpoint_get_key(endpoint), "tcp://host:514");

  log_dest_endpoint_free(endpoint);
}

Test(endpoint, an_endpoint_nobody_tried_is_reachable)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");

  cr_assert(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_eq(log_dest_endpoint_get_observed_state(endpoint), LDE_OBSERVED_UNKNOWN);
  cr_assert_eq(log_dest_endpoint_get_admin_state(endpoint), LDE_ADMIN_AUTO);

  log_dest_endpoint_free(endpoint);
}

Test(endpoint, reachable_while_any_reporter_is_connected)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a, b;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_init(&b, endpoint);

  log_dest_endpoint_reporter_failed(&a, "connection refused");
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_eq(log_dest_endpoint_get_observed_state(endpoint), LDE_OBSERVED_UNREACHABLE);

  log_dest_endpoint_reporter_connected(&b);
  cr_assert(log_dest_endpoint_is_reachable(endpoint));

  /* b still holds a connection, a's failure (e.g. a TLS mismatch) does not count */
  log_dest_endpoint_reporter_failed(&a, "certificate verify failed");
  cr_assert(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_eq(log_dest_endpoint_get_observed_state(endpoint), LDE_OBSERVED_REACHABLE);

  gchar *last_error = log_dest_endpoint_dup_last_error(endpoint);
  cr_assert_str_eq(last_error, "certificate verify failed");
  g_free(last_error);

  log_dest_endpoint_reporter_failed(&b, "connection reset by peer");
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));

  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_reporter_deinit(&b);
  log_dest_endpoint_free(endpoint);
}

Test(endpoint, orderly_disconnect_keeps_the_outcome_of_the_last_attempt)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a;
  log_dest_endpoint_reporter_init(&a, endpoint);

  log_dest_endpoint_reporter_connected(&a);
  log_dest_endpoint_reporter_connected(&a);
  log_dest_endpoint_reporter_disconnected(&a);
  cr_assert_eq(endpoint->connected_reporters, 0);
  cr_assert(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_eq(log_dest_endpoint_get_observed_state(endpoint), LDE_OBSERVED_REACHABLE);

  log_dest_endpoint_reporter_connected(&a);
  log_dest_endpoint_reporter_deinit(&a);
  cr_assert_eq(endpoint->connected_reporters, 0);

  log_dest_endpoint_free(endpoint);
}

Test(endpoint, admin_state_overrides_the_observed_state)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a;
  log_dest_endpoint_reporter_init(&a, endpoint);

  log_dest_endpoint_reporter_connected(&a);
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_DISABLED);
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_eq(log_dest_endpoint_get_observed_state(endpoint), LDE_OBSERVED_REACHABLE);

  log_dest_endpoint_reporter_failed(&a, "connection refused");
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_FORCED_UP);
  cr_assert(log_dest_endpoint_is_reachable(endpoint));

  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_AUTO);
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));

  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_free(endpoint);
}

Test(endpoint, a_reporter_with_a_failed_attempt_is_not_reachable_through_others)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a, b;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_init(&b, endpoint);

  cr_assert(log_dest_endpoint_reporter_is_reachable(&a));

  log_dest_endpoint_reporter_connected(&a);
  log_dest_endpoint_reporter_failed(&b, "certificate verify failed");
  cr_assert(log_dest_endpoint_is_reachable(endpoint));
  cr_assert(log_dest_endpoint_reporter_is_reachable(&a));
  cr_assert_not(log_dest_endpoint_reporter_is_reachable(&b));

  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_FORCED_UP);
  cr_assert(log_dest_endpoint_reporter_is_reachable(&b));

  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_DISABLED);
  cr_assert_not(log_dest_endpoint_reporter_is_reachable(&a));

  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_AUTO);
  log_dest_endpoint_reporter_connected(&b);
  cr_assert(log_dest_endpoint_reporter_is_reachable(&b));

  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_reporter_deinit(&b);
  log_dest_endpoint_free(endpoint);
}

static void
_count_wakeup(gpointer user_data)
{
  gint *wakeups = user_data;
  (*wakeups)++;
}

Test(endpoint, unconnected_subscribers_are_woken_up_when_the_endpoint_becomes_reachable)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a, b;
  gint a_wakeups = 0, b_wakeups = 0;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_init(&b, endpoint);
  log_dest_endpoint_reporter_subscribe(&a, _count_wakeup, &a_wakeups);
  log_dest_endpoint_reporter_subscribe(&b, _count_wakeup, &b_wakeups);

  log_dest_endpoint_reporter_failed(&a, "connection refused");
  log_dest_endpoint_reporter_failed(&b, "connection refused");
  cr_assert_eq(a_wakeups + b_wakeups, 0);

  /* a reconnected on its own, b should retry now instead of after its time-reopen() */
  log_dest_endpoint_reporter_connected(&a);
  cr_assert_eq(a_wakeups, 0);
  cr_assert_eq(b_wakeups, 1);

  /* no transition, no wakeup */
  log_dest_endpoint_reporter_connected(&a);
  cr_assert_eq(b_wakeups, 1);

  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_DISABLED);
  log_dest_endpoint_reporter_unsubscribe(&a);
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_AUTO);
  cr_assert_eq(b_wakeups, 2);

  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_reporter_deinit(&b);
  cr_assert_null(endpoint->subscribers);
  log_dest_endpoint_free(endpoint);
}

Test(endpoint, status_is_a_snapshot_of_the_endpoint)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a, b;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_init(&b, endpoint);

  log_dest_endpoint_reporter_failed(&a, "refused");
  log_dest_endpoint_reporter_connected(&b);
  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_DISABLED);

  LogDestEndpointStatus status;
  log_dest_endpoint_get_status(endpoint, &status);
  cr_assert_not(status.reachable);
  cr_assert_str_eq(log_dest_endpoint_observed_state_to_str(status.observed_state), "reachable");
  cr_assert_str_eq(log_dest_endpoint_admin_state_to_str(status.admin_state), "disabled");
  cr_assert_eq(status.connected_reporters, 1);
  cr_assert_eq(status.last_change, log_dest_endpoint_get_last_change(endpoint));
  cr_assert_str_eq(status.last_error, "refused");
  log_dest_endpoint_status_clear(&status);
  cr_assert_null(status.last_error);

  log_dest_endpoint_set_admin_state(endpoint, LDE_ADMIN_AUTO);
  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_reporter_deinit(&b);
  log_dest_endpoint_free(endpoint);
}

static void
_collect_reporter_name(LogDestEndpointReporter *reporter, gpointer user_data)
{
  GString *names = user_data;

  g_string_append_printf(names, "%s;", reporter->name);
}

Test(endpoint, reporters_can_be_listed_by_name_and_woken_up_on_demand)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a, b;
  gint a_wakeups = 0, b_wakeups = 0;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_set_name(&a, "d_network#0");
  log_dest_endpoint_reporter_init(&b, endpoint);
  log_dest_endpoint_reporter_set_name(&b, "d_syslog#0");
  log_dest_endpoint_reporter_subscribe(&a, _count_wakeup, &a_wakeups);
  log_dest_endpoint_reporter_subscribe(&b, _count_wakeup, &b_wakeups);

  GString *names = g_string_new("");
  log_dest_endpoint_foreach_reporter(endpoint, _collect_reporter_name, names);
  cr_assert(g_str_equal(names->str, "d_network#0;d_syslog#0;") || g_str_equal(names->str, "d_syslog#0;d_network#0;"),
            "unexpected reporters: %s", names->str);
  g_string_free(names, TRUE);

  /* syslog-ng-ctl endpoint probe: only those without a connection retry */
  log_dest_endpoint_reporter_connected(&a);
  log_dest_endpoint_wake_up_reporters(endpoint);
  cr_assert_eq(a_wakeups, 0);
  cr_assert_eq(b_wakeups, 1);

  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_reporter_deinit(&b);
  log_dest_endpoint_free(endpoint);
}

Test(endpoint, only_one_health_check_can_claim_an_endpoint)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  gchar *current_owner = NULL;

  cr_assert(log_dest_endpoint_claim_health_check(endpoint, "d_first#0", "tcp-connect()", TRUE, &current_owner));
  cr_assert_not(log_dest_endpoint_claim_health_check(endpoint, "d_second#0", "tcp-connect()", TRUE, &current_owner));
  cr_assert_str_eq(current_owner, "d_first#0");
  g_free(current_owner);

  log_dest_endpoint_unclaim_health_check(endpoint);
  cr_assert(log_dest_endpoint_claim_health_check(endpoint, "d_second#0", "tcp-connect()", TRUE, &current_owner));

  log_dest_endpoint_unclaim_health_check(endpoint);
  log_dest_endpoint_free(endpoint);
}

Test(endpoint, a_liveness_verdict_overrides_the_destinations)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a;
  gint wakeups = 0;
  gchar *current_owner = NULL;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_subscribe(&a, _count_wakeup, &wakeups);

  cr_assert(log_dest_endpoint_claim_health_check(endpoint, "d_network#0", "tcp-connect()", TRUE, &current_owner));
  log_dest_endpoint_reporter_connected(&a);

  /* e.g. a half-open connection: the server is gone, but the destination did not notice yet */
  log_dest_endpoint_report_probe_verdict(endpoint, FALSE, "Connection refused");
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_not(log_dest_endpoint_reporter_is_reachable(&a));
  gchar *last_error = log_dest_endpoint_dup_last_error(endpoint);
  cr_assert_str_eq(last_error, "health-check: Connection refused");
  g_free(last_error);

  log_dest_endpoint_reporter_failed(&a, "reset");
  log_dest_endpoint_report_probe_verdict(endpoint, TRUE, NULL);
  cr_assert(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_eq(wakeups, 1);

  /* without the health check, the destinations decide again */
  log_dest_endpoint_unclaim_health_check(endpoint);
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));

  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_free(endpoint);
}

Test(endpoint, a_recovery_verdict_only_recovers_the_endpoint)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a;
  gint wakeups = 0;
  gchar *current_owner = NULL;
  log_dest_endpoint_reporter_init(&a, endpoint);
  log_dest_endpoint_reporter_subscribe(&a, _count_wakeup, &wakeups);

  cr_assert(log_dest_endpoint_claim_health_check(endpoint, "d_network#0", "tcp-connect()", FALSE, &current_owner));
  log_dest_endpoint_reporter_connected(&a);
  log_dest_endpoint_report_probe_verdict(endpoint, FALSE, "Connection refused");
  cr_assert(log_dest_endpoint_is_reachable(endpoint));

  log_dest_endpoint_reporter_failed(&a, "refused");
  cr_assert_not(log_dest_endpoint_is_reachable(endpoint));
  log_dest_endpoint_report_probe_verdict(endpoint, TRUE, NULL);
  cr_assert(log_dest_endpoint_is_reachable(endpoint));
  cr_assert_eq(wakeups, 1);

  log_dest_endpoint_unclaim_health_check(endpoint);
  log_dest_endpoint_reporter_deinit(&a);
  log_dest_endpoint_free(endpoint);
}

Test(endpoint, metrics_follow_the_endpoint)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  LogDestEndpointReporter a;
  log_dest_endpoint_reporter_init(&a, endpoint);

  StatsCounterItem *reachable = _get_counter(endpoint, METRIC(endpoint_reachable));
  StatsCounterItem *failures = _get_counter(endpoint, METRIC(endpoint_connection_failures_total));
  cr_assert_not_null(reachable);
  cr_assert_not_null(failures);
  cr_assert_eq(stats_counter_get(reachable), 1);

  log_dest_endpoint_reporter_failed(&a, "connection refused");
  log_dest_endpoint_reporter_failed(&a, "connection refused");
  cr_assert_eq(stats_counter_get(reachable), 0);
  cr_assert_eq(stats_counter_get(failures), 2);

  log_dest_endpoint_reporter_connected(&a);
  cr_assert_eq(stats_counter_get(reachable), 1);

  log_dest_endpoint_reporter_deinit(&a);

  log_dest_endpoint_free(endpoint);

  StatsClusterLabel labels[2];
  StatsClusterKey sc_key;
  _init_sc_key(&sc_key, labels, "tcp", "host:514", METRIC(endpoint_reachable));

  /* never assert with the stats lock held: the teardown would deadlock on it */
  stats_lock();
  StatsCluster *sc = stats_get_cluster(&sc_key);
  gboolean orphaned = sc && stats_cluster_is_orphaned(sc);
  stats_unlock();
  cr_assert(orphaned);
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

TestSuite(endpoint, .init = setup, .fini = teardown);
