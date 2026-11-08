/*
 * Copyright (c) 2018 Balazs Scheidler
 * Copyright (c) 2018 Balabit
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
#include <criterion/new/assert.h>

#include "http-loadbalancer.h"
#include "apphook.h"
#include "scratch-buffers.h"
#include "cfg.h"
#include "plugin.h"

#include <unistd.h>

#define NUM_TARGETS 5
#define NUM_CLIENTS 16


static HTTPLoadBalancer *
_construct_load_balancer(void)
{
  HTTPLoadBalancer *lb;

  lb = http_load_balancer_new();
  for (gint i = 0; i < NUM_TARGETS; i++)
    {
      gchar url[256];
      g_snprintf(url, sizeof(url), "http://localhost:%d", 8000 + i);
      GError *error = NULL;
      cr_assert(http_load_balancer_add_target(lb, url, &error));
    }
  return lb;
}

static void
_setup_lb_clients(HTTPLoadBalancer *lb, HTTPLoadBalancerClient *lbc, gint num)
{
  for (gint i = 0; i < num; i++)
    http_lb_client_init(&lbc[i], lb);
}

static void
_teardown_lb_clients(HTTPLoadBalancer *lb, HTTPLoadBalancerClient *lbc, gint num)
{
  for (gint i = 0; i < num; i++)
    http_lb_client_deinit(&lbc[i]);
}

Test(http_loadbalancer, construct_and_free)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, target_index_is_set_as_urls_are_added_to_the_array_index)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();

  for (gint i = 0; i < lb->num_targets; i++)
    cr_assert(eq(int, lb->targets[i].index, i));
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, number_of_clients_is_tracked_in_num_clients)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc[NUM_CLIENTS];

  for (gint i = 0; i < G_N_ELEMENTS(lbc); i++)
    {
      http_lb_client_init(&lbc[i], lb);
      cr_assert(eq(int, lb->num_clients, i + 1));
    }
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, choose_target_selects_the_first_operational_target)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc;
  http_lb_client_init(&lbc, lb);

  LogMessage *msg = log_msg_new_empty();
  LogTemplateOptions options;
  log_template_options_defaults(&options);
  GString *url = g_string_new(NULL);

  HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc);

  http_lb_target_format_templated_url(target, msg, &options, url);
  cr_assert(eq(str, url->str, "http://localhost:8000"));
  cr_assert(eq(int, target->state, HTTP_TARGET_OPERATIONAL));

  g_string_free(url, TRUE);
  log_template_options_destroy(&options);
  log_msg_unref(msg);
  http_lb_client_deinit(&lbc);
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, choose_target_escapes_templated_url)
{
  GError *error = NULL;
  HTTPLoadBalancer *lb = http_load_balancer_new();
  cr_assert(http_load_balancer_add_target(lb, "http://localhost:8000/${my_field}", &error));

  HTTPLoadBalancerClient lbc;
  http_lb_client_init(&lbc, lb);

  LogMessage *msg = log_msg_new_empty();
  log_msg_set_value_by_name(msg, "my_field", "foo bar", -1);

  LogTemplateOptions options;
  log_template_options_defaults(&options);
  GString *url = g_string_new(NULL);

  HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc);

  http_lb_target_format_templated_url(target, msg, &options, url);
  cr_assert(eq(str, url->str, "http://localhost:8000/foo%20bar"));
  cr_assert(eq(int, target->state, HTTP_TARGET_OPERATIONAL));

  g_string_free(url, TRUE);
  log_template_options_destroy(&options);
  log_msg_unref(msg);
  http_lb_client_deinit(&lbc);
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, url_fixedness_classification)
{
  GError *error = NULL;

  /* Literal URL: not templated, fixed. */
  {
    HTTPLoadBalancer *lb = http_load_balancer_new();
    cr_assert(http_load_balancer_add_target(lb, "http://localhost:8000/path", &error));
    cr_assert(not(http_load_balancer_is_url_templated(lb)));
    cr_assert(http_load_balancer_is_url_fixed(lb));
    http_load_balancer_free(lb);
  }

  /* Message-dependent macro: templated and not fixed. */
  {
    HTTPLoadBalancer *lb = http_load_balancer_new();
    cr_assert(http_load_balancer_add_target(lb, "http://localhost:8000/${HOST}", &error));
    cr_assert(http_load_balancer_is_url_templated(lb));
    cr_assert(not(http_load_balancer_is_url_fixed(lb)));
    http_load_balancer_free(lb);
  }

  /* Pure simple-func with literal argument: templated but still fixed:
   * $(url-encode literal) inside SCL-wrapped URLs should not require worker-partition-key(). */
  {
    HTTPLoadBalancer *lb = http_load_balancer_new();
    cr_assert(http_load_balancer_add_target(lb,
                                            "http://localhost:8000/$(url-encode /aws/lambda/fn)",
                                            &error));
    cr_assert(http_load_balancer_is_url_templated(lb));
    cr_assert(http_load_balancer_is_url_fixed(lb));
    http_load_balancer_free(lb);
  }

  /* Simple-func with a message-dependent argument: not fixed. */
  {
    HTTPLoadBalancer *lb = http_load_balancer_new();
    cr_assert(http_load_balancer_add_target(lb,
                                            "http://localhost:8000/$(url-encode ${HOST})",
                                            &error));
    cr_assert(http_load_balancer_is_url_templated(lb));
    cr_assert(not(http_load_balancer_is_url_fixed(lb)));
    http_load_balancer_free(lb);
  }
}

Test(http_loadbalancer, choose_target_balances_clients_to_targets)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc[NUM_CLIENTS];
  gint target_counts[NUM_TARGETS] = {0};

  _setup_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));

  /* count number of workers on each target */
  for (gint i = 0; i < G_N_ELEMENTS(lbc); i++)
    {
      HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc[i]);

      target_counts[target->index]++;
    }

  for (gint i = 0; i < NUM_TARGETS; i++)
    {
      gint expected_number_of_workers = NUM_CLIENTS / NUM_TARGETS;

      /* we might have one more client, if the number of workers is not
       * divisible by the number of targets. The load balancer allocates
       * the first couple of targets for the excess.
       */

      cr_expect(target_counts[i] - expected_number_of_workers <= 1 &&
                target_counts[i] - expected_number_of_workers >= 0,
                "The target %d is not balanced, expected_number_of_workers=%d, actual=%d",
                i, expected_number_of_workers, target_counts[i]);
    }

  _teardown_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, choose_target_tries_to_stay_affine_to_the_current_target)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc[NUM_CLIENTS];

  _setup_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));

  for (gint i = 0; i < G_N_ELEMENTS(lbc); i++)
    {
      HTTPLoadBalancerTarget *initial_target = http_load_balancer_choose_target(lb, &lbc[i]);
      for (gint n = 0; n < 100; n++)
        {
          HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc[i]);
          cr_assert(eq(ptr, initial_target, target));
        }
    }

  _teardown_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));
  http_load_balancer_free(lb);
}

static inline gboolean
_should_fail_this_target(HTTPLoadBalancerTarget *target)
{
  return (target->index % 2) != 0;
}

Test(http_loadbalancer, failed_target_is_taken_out_of_rotation)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc[NUM_CLIENTS];
  gint target_counts[NUM_TARGETS] = {0};
  gint failing_targets = 0;

  _setup_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));

  for (gint i = 0; i < G_N_ELEMENTS(lbc); i++)
    {
      HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc[i]);

      cr_assert(not(zero(ptr, target)));
      /* fail every second */
      if (_should_fail_this_target(target))
        {
          http_load_balancer_set_target_failed(lb, target);
          failing_targets++;
        }
      else
        http_load_balancer_set_target_successful(lb, target);
    }

  /* check that our lbc's still get operational targets */
  for (gint i = 0; i < G_N_ELEMENTS(lbc); i++)
    {
      HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc[i]);

      cr_assert(not(_should_fail_this_target(target)),
                "HTTPLoadBalancer returned a target that was marked as failed, index=%d",
                target->index);
      cr_assert(eq(int, target->state, HTTP_TARGET_OPERATIONAL));
      target_counts[target->index]++;
    }

  /* check that we balance the load on the remaining targets properly */
  for (gint i = 0; i < NUM_TARGETS; i++)
    {
      if (_should_fail_this_target(&lb->targets[i]))
        {
          cr_expect(eq(int, lb->targets[i].state, HTTP_TARGET_FAILED));
        }
      else
        {
          gint expected_number_of_workers = NUM_CLIENTS / (NUM_TARGETS - failing_targets);
          cr_expect(target_counts[i] - expected_number_of_workers <= 1 &&
                    target_counts[i] - expected_number_of_workers >= 0,
                    "The target %d is not balanced, expected_number_of_workers=%d, actual=%d",
                    i, expected_number_of_workers, target_counts[i]);
        }
    }

  _teardown_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, number_of_failed_targets_is_tracked_even_if_the_same_target_is_failed_multiple_times)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc;

  _setup_lb_clients(lb, &lbc, 1);

  /* make all targets to the failed state */
  for (gint i = 0; i < NUM_TARGETS; i++)
    {
      HTTPLoadBalancerTarget *target = &lb->targets[i];

      http_load_balancer_set_target_failed(lb, target);
      cr_assert(eq(int, lb->num_failed_targets, i + 1));
      http_load_balancer_set_target_failed(lb, target);
      cr_assert(eq(int, lb->num_failed_targets, i + 1));
      http_load_balancer_set_target_successful(lb, target);
      cr_assert(eq(int, lb->num_failed_targets, i));
      http_load_balancer_set_target_successful(lb, target);
      cr_assert(eq(int, lb->num_failed_targets, i));
      http_load_balancer_set_target_failed(lb, target);
      cr_assert(eq(int, lb->num_failed_targets, i + 1));
    }

  _teardown_lb_clients(lb, &lbc, 1);
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, if_all_targets_fail_the_least_recently_failed_one_is_tried)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc;

  _setup_lb_clients(lb, &lbc, 1);

  /* make all targets to the failed state */
  for (gint i = NUM_TARGETS - 1; i >= 0; i--)
    {
      HTTPLoadBalancerTarget *target = &lb->targets[i];

      http_load_balancer_set_target_failed(lb, target);
      sleep(1);
    }

  /* check that we get the least recently failed target */
  HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc);

  cr_assert(ne(int, target->state, HTTP_TARGET_OPERATIONAL));
  cr_assert(eq(int, target->index, NUM_TARGETS - 1));
  http_load_balancer_set_target_failed(lb, target);

  target = http_load_balancer_choose_target(lb, &lbc);

  cr_assert(ne(int, target->state, HTTP_TARGET_OPERATIONAL));
  cr_assert(eq(int, target->index, NUM_TARGETS - 2));
  http_load_balancer_set_target_failed(lb, target);

  target = http_load_balancer_choose_target(lb, &lbc);

  cr_assert(ne(int, target->state, HTTP_TARGET_OPERATIONAL));
  cr_assert(eq(int, target->index, NUM_TARGETS - 3));

  _teardown_lb_clients(lb, &lbc, 1);
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, failed_servers_are_reattempted_after_recovery_time)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();
  HTTPLoadBalancerClient lbc[NUM_CLIENTS];
  HTTPLoadBalancerTarget *target;

  http_load_balancer_set_recovery_timeout(lb, 1);
  _setup_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));

  http_load_balancer_set_target_failed(lb, &lb->targets[0]);

  for (gint i = 0; i < G_N_ELEMENTS(lbc); i++)
    {
      target = http_load_balancer_choose_target(lb, &lbc[i]);
      cr_assert(eq(int, target->state, HTTP_TARGET_OPERATIONAL),
                "As it seems the test lost its race against the load"
                "balancer's 1 seconds recovery timeout.  You can always bump"
                "the timeout a bit higher, but hey this loop is 16 iterations"
                "long, that should be doable in 1 second.");
    }
  sleep(1);
  target = http_load_balancer_choose_target(lb, &lbc[0]);
  cr_assert(eq(int, target->state, HTTP_TARGET_FAILED));

  _teardown_lb_clients(lb, lbc, G_N_ELEMENTS(lbc));
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, drop_targets_resets_the_target_list)
{
  HTTPLoadBalancer *lb = _construct_load_balancer();

  cr_assert(ne(int, lb->num_targets, 0));
  http_load_balancer_drop_all_targets(lb);
  cr_assert(eq(int, lb->num_targets, 0));
  http_load_balancer_free(lb);
}

static void
_assert_endpoint_url(const gchar *url, const gchar *expected)
{
  HTTPLoadBalancer *lb = http_load_balancer_new();
  GError *error = NULL;
  cr_assert(http_load_balancer_add_target(lb, url, &error));

  gchar *endpoint_url = http_lb_target_format_endpoint_url(&lb->targets[0]);
  cr_assert_str_eq(endpoint_url, expected);
  g_free(endpoint_url);
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, templated_urls_are_tracked_by_their_scheme_and_authority)
{
  _assert_endpoint_url("http://localhost:8000/push", "http://localhost:8000/push");
  _assert_endpoint_url("http://localhost:8000/${HOST}/push", "http://localhost:8000");
  _assert_endpoint_url("https://user@loki.example/api?tenant=$PROGRAM", "https://user@loki.example");
}

/* endpoints of the targets */

static HTTPLoadBalancer *
_construct_load_balancer_with_endpoints(LogDestEndpoint **endpoints, gint num)
{
  HTTPLoadBalancer *lb = http_load_balancer_new();

  for (gint i = 0; i < num; i++)
    {
      gchar url[256];
      g_snprintf(url, sizeof(url), "http://localhost:%d", 8000 + i);
      GError *error = NULL;
      cr_assert(http_load_balancer_add_target(lb, url, &error));
    }

  for (gint i = 0; i < num; i++)
    {
      gchar address[64];
      g_snprintf(address, sizeof(address), "localhost:%d", 8000 + i);
      endpoints[i] = log_dest_endpoint_new("http", address);
      http_load_balancer_attach_endpoint(lb, &lb->targets[i], endpoints[i], "d_http/url");
    }
  return lb;
}

static void
_free_load_balancer_with_endpoints(HTTPLoadBalancer *lb, LogDestEndpoint **endpoints, gint num)
{
  for (gint i = 0; i < num; i++)
    {
      cr_assert_eq(http_load_balancer_detach_endpoint(lb, &lb->targets[i]), endpoints[i]);
      log_dest_endpoint_free(endpoints[i]);
    }
  http_load_balancer_free(lb);
}

Test(http_loadbalancer, targets_report_to_their_endpoints)
{
  LogDestEndpoint *endpoints[2];
  HTTPLoadBalancer *lb = _construct_load_balancer_with_endpoints(endpoints, 2);
  HTTPLoadBalancerClient lbc;
  _setup_lb_clients(lb, &lbc, 1);

  HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc);
  cr_assert_eq(target->index, 0);

  http_load_balancer_set_target_failed(lb, target);
  cr_assert_not(log_dest_endpoint_is_reachable(endpoints[0]));

  http_load_balancer_set_target_successful(lb, target);
  cr_assert(log_dest_endpoint_is_reachable(endpoints[0]));

  _teardown_lb_clients(lb, &lbc, 1);
  _free_load_balancer_with_endpoints(lb, endpoints, 2);
}

Test(http_loadbalancer, targets_with_unreachable_endpoints_are_skipped)
{
  LogDestEndpoint *endpoints[2];
  HTTPLoadBalancer *lb = _construct_load_balancer_with_endpoints(endpoints, 2);
  HTTPLoadBalancerClient lbc;
  _setup_lb_clients(lb, &lbc, 1);

  /* e.g. disabled using syslog-ng-ctl */
  log_dest_endpoint_set_admin_state(endpoints[0], LDE_ADMIN_DISABLED);
  cr_assert_eq(http_load_balancer_choose_target(lb, &lbc)->index, 1);

  log_dest_endpoint_set_admin_state(endpoints[0], LDE_ADMIN_AUTO);
  _teardown_lb_clients(lb, &lbc, 1);
  _free_load_balancer_with_endpoints(lb, endpoints, 2);
}

Test(http_loadbalancer, failed_targets_are_back_as_soon_as_their_endpoint_is_reachable)
{
  LogDestEndpoint *endpoints[2];
  HTTPLoadBalancer *lb = _construct_load_balancer_with_endpoints(endpoints, 2);
  http_load_balancer_set_recovery_timeout(lb, 3600);
  HTTPLoadBalancerClient lbc;
  _setup_lb_clients(lb, &lbc, 1);

  HTTPLoadBalancerTarget *target = http_load_balancer_choose_target(lb, &lbc);
  http_load_balancer_set_target_failed(lb, target);
  cr_assert_eq(http_load_balancer_choose_target(lb, &lbc)->index, 1);
  cr_assert_eq(lb->num_failed_targets, 1);

  /* e.g. another destination or a health check gets through */
  LogDestEndpointReporter other;
  log_dest_endpoint_reporter_init(&other, endpoints[0]);
  log_dest_endpoint_reporter_connected(&other);

  http_load_balancer_choose_target(lb, &lbc);
  cr_assert_eq(lb->num_failed_targets, 0);
  cr_assert_eq(lb->targets[0].state, HTTP_TARGET_OPERATIONAL);

  log_dest_endpoint_reporter_deinit(&other);
  _teardown_lb_clients(lb, &lbc, 1);
  _free_load_balancer_with_endpoints(lb, endpoints, 2);
}

Test(http_loadbalancer, unreachable_if_the_endpoints_of_all_targets_are_down)
{
  LogDestEndpoint *endpoints[2];
  HTTPLoadBalancer *lb = _construct_load_balancer_with_endpoints(endpoints, 2);

  cr_assert(http_load_balancer_is_reachable(lb));
  log_dest_endpoint_set_admin_state(endpoints[0], LDE_ADMIN_DISABLED);
  cr_assert(http_load_balancer_is_reachable(lb));
  log_dest_endpoint_set_admin_state(endpoints[1], LDE_ADMIN_DISABLED);
  cr_assert_not(http_load_balancer_is_reachable(lb));

  log_dest_endpoint_set_admin_state(endpoints[0], LDE_ADMIN_AUTO);
  log_dest_endpoint_set_admin_state(endpoints[1], LDE_ADMIN_AUTO);
  cr_assert(http_load_balancer_is_reachable(lb));
  _free_load_balancer_with_endpoints(lb, endpoints, 2);
}

Test(http_loadbalancer, failed_targets_make_it_reachable_once_due_to_be_retried)
{
  LogDestEndpoint *endpoints[2];
  HTTPLoadBalancer *lb = _construct_load_balancer_with_endpoints(endpoints, 2);
  http_load_balancer_set_recovery_timeout(lb, 3600);

  http_load_balancer_set_target_failed(lb, &lb->targets[0]);
  http_load_balancer_set_target_failed(lb, &lb->targets[1]);
  cr_assert_not(http_load_balancer_is_reachable(lb));

  http_load_balancer_set_recovery_timeout(lb, 0);
  cr_assert(http_load_balancer_is_reachable(lb));
  _free_load_balancer_with_endpoints(lb, endpoints, 2);
}

static void
_count_recoveries(gpointer user_data)
{
  (*(gint *) user_data)++;
}

Test(http_loadbalancer, the_owner_is_notified_when_the_endpoint_of_a_target_recovers)
{
  LogDestEndpoint *endpoints[2];
  HTTPLoadBalancer *lb = _construct_load_balancer_with_endpoints(endpoints, 2);
  gint recoveries = 0;
  http_load_balancer_set_on_target_recovered(lb, _count_recoveries, &recoveries);
  http_load_balancer_set_recovery_timeout(lb, 3600);

  http_load_balancer_set_target_failed(lb, &lb->targets[0]);
  http_load_balancer_set_target_failed(lb, &lb->targets[1]);
  cr_assert_not(http_load_balancer_is_reachable(lb));

  /* e.g. a health check gets through */
  LogDestEndpointReporter other;
  log_dest_endpoint_reporter_init(&other, endpoints[1]);
  log_dest_endpoint_reporter_connected(&other);
  cr_assert_eq(recoveries, 1);
  cr_assert(http_load_balancer_is_reachable(lb));

  log_dest_endpoint_reporter_deinit(&other);
  _free_load_balancer_with_endpoints(lb, endpoints, 2);
}

void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
  cfg_load_module(configuration, "basicfuncs");
}

void
teardown(void)
{
  scratch_buffers_explicit_gc();
  if (configuration)
    cfg_free(configuration);
  configuration = NULL;
  app_shutdown();
}

TestSuite(http_loadbalancer, .init = setup, .fini = teardown);
