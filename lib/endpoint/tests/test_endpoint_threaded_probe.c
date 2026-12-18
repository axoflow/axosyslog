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

#include "endpoint/endpoint-threaded-probe.h"
#include "mainloop.h"
#include "apphook.h"

#include <iv.h>

/* run() blocks until the test lets it go */
static GMutex lock;
static GCond cond;
static gboolean running;
static gboolean released;
static gint destroyed;

typedef struct _TestProbe
{
  LogDestEndpointThreadedProbe super;
  gboolean succeed;
} TestProbe;

static gboolean
_run(LogDestEndpointThreadedProbe *s, gint timeout, gchar **error)
{
  TestProbe *self = (TestProbe *) s;

  g_mutex_lock(&lock);
  running = TRUE;
  g_cond_broadcast(&cond);
  while (!released)
    g_cond_wait(&cond, &lock);
  released = FALSE;
  running = FALSE;
  g_mutex_unlock(&lock);

  if (!self->succeed)
    *error = g_strdup_printf("failed within %d seconds", timeout);
  return self->succeed;
}

static void
_destroy(LogDestEndpointThreadedProbe *s)
{
  g_atomic_int_inc(&destroyed);
}

static LogDestEndpointProbe *
_probe_new(LogDestEndpoint *endpoint, gboolean succeed)
{
  TestProbe *self = g_new0(TestProbe, 1);

  log_dest_endpoint_threaded_probe_init_instance(&self->super, endpoint);
  self->super.run = _run;
  self->super.destroy = _destroy;
  self->succeed = succeed;
  log_dest_endpoint_threaded_probe_start_thread(&self->super);
  return &self->super.super;
}

static void
_wait_until_running(void)
{
  g_mutex_lock(&lock);
  while (!running)
    g_cond_wait(&cond, &lock);
  g_mutex_unlock(&lock);
}

static void
_release(void)
{
  g_mutex_lock(&lock);
  released = TRUE;
  g_cond_broadcast(&cond);
  g_mutex_unlock(&lock);
}

typedef struct _Result
{
  gint calls;
  gboolean success;
  gchar *error;
} Result;

static void
_done(gboolean success, const gchar *error, gpointer user_data)
{
  Result *result = (Result *) user_data;

  result->calls++;
  result->success = success;
  result->error = g_strdup(error);
  iv_quit();
}

static void
_assert_result(LogDestEndpointProbe *probe, gboolean expected_success, const gchar *expected_error)
{
  Result result = { 0 };

  log_dest_endpoint_probe_start(probe, 3, _done, &result);
  _wait_until_running();
  _release();
  iv_main();

  cr_assert_eq(result.calls, 1);
  cr_assert_eq(result.success, expected_success);
  if (expected_error)
    cr_assert_str_eq(result.error, expected_error);
  else
    cr_assert_null(result.error);
  g_free(result.error);
}

Test(endpoint_threaded_probe, requests_run_in_the_thread_and_report_in_the_main_loop)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");

  LogDestEndpointProbe *probe = _probe_new(endpoint, TRUE);
  _assert_result(probe, TRUE, NULL);
  _assert_result(probe, TRUE, NULL);
  log_dest_endpoint_probe_free(probe);

  probe = _probe_new(endpoint, FALSE);
  _assert_result(probe, FALSE, "failed within 3 seconds");
  log_dest_endpoint_probe_free(probe);

  log_dest_endpoint_free(endpoint);
}

Test(endpoint_threaded_probe, a_probe_freed_during_a_request_is_freed_by_its_thread)
{
  LogDestEndpoint *endpoint = log_dest_endpoint_new("tcp", "host:514");
  Result result = { 0 };

  LogDestEndpointProbe *probe = _probe_new(endpoint, TRUE);
  log_dest_endpoint_probe_start(probe, 3, _done, &result);
  _wait_until_running();

  log_dest_endpoint_probe_free(probe);
  cr_assert_eq(g_atomic_int_get(&destroyed), 0);
  _release();

  for (gint i = 0; i < 500 && g_atomic_int_get(&destroyed) == 0; i++)
    g_usleep(10000);
  cr_assert_eq(g_atomic_int_get(&destroyed), 1);
  cr_assert_eq(result.calls, 0);

  log_dest_endpoint_free(endpoint);
}

static void
setup(void)
{
  app_startup();
  main_thread_handle = get_thread_id();
  destroyed = 0;
  running = released = FALSE;
}

static void
teardown(void)
{
  app_shutdown();
}

TestSuite(endpoint_threaded_probe, .init = setup, .fini = teardown);
