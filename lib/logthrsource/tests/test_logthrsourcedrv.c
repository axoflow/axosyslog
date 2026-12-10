/*
 * Copyright (c) 2018 Balabit
 * Copyright (c) 2018 László Várady <laszlo.varady@balabit.com>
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
#include "libtest/cr_template.h"

#include "logthrsource/logthrsourcedrv.h"
#include "apphook.h"
#include "mainloop.h"
#include "mainloop-worker.h"
#include "cfg.h"
#include "stats/stats-counter.h"
#include "logsource.h"
#include "timeutils/cache.h"
#include "timeutils/misc.h"

typedef struct _TestThreadedSourceDriver
{
  LogThreadedSourceDriver super;
  gint num_of_messages_to_generate;
  gboolean suspended;
  gboolean exit_requested;
  gboolean blocking_post;
  gboolean check_realtime;
  gboolean realtime_advanced;
  gboolean check_iv_now;
  gboolean iv_now_advanced;

  GList *pending_msgs;
} TestThreadedSourceDriver;

MainLoopOptions main_loop_options = {0};
MainLoop *main_loop;

static void _worker_request_exit(LogThreadedSourceWorker *s);
static void _worker_run_simple(LogThreadedSourceWorker *s);
static void _worker_run_using_blocking_posts(LogThreadedSourceWorker *s);
static void _worker_run_checking_realtime(LogThreadedSourceWorker *s);
static void _worker_run_checking_iv_now(LogThreadedSourceWorker *s);

static const gchar *
_generate_persist_name(const LogPipe *s)
{
  return "test_threaded_source_driver";
}

static void
_format_stats_key(LogThreadedSourceDriver *s, StatsClusterKeyBuilder *kb)
{
  stats_cluster_key_builder_add_legacy_label(kb, stats_cluster_label("driver", "test_threaded_source_driver_stats"));
}

static void
_source_queue_mock(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  LogSource *self = (LogSource *) s;

  stats_counter_inc(self->metrics.recvd_messages);
  log_pipe_forward_msg(s, msg, path_options);
}

static LogSource *
_get_source(TestThreadedSourceDriver *self)
{
  return (LogSource *) self->super.workers[0];
}

gboolean
test_threaded_source_driver_init_method(LogPipe *s)
{

  TestThreadedSourceDriver *self = (TestThreadedSourceDriver *)s;

  if (!log_threaded_source_driver_init_method(s))
    return FALSE;

  /* mock out the hard-coded DNS lookup calls inside log_source_queue() */
  _get_source(self)->super.queue = _source_queue_mock;

  return TRUE;
}


static LogThreadedSourceWorker *
_construct_worker(LogThreadedSourceDriver *s, gint worker_index)
{
  TestThreadedSourceDriver *self = (TestThreadedSourceDriver *) s;

  LogThreadedSourceWorker *worker = g_new0(LogThreadedSourceWorker, 1);
  log_threaded_source_worker_init_instance(worker, s, worker_index);

  worker->request_exit = _worker_request_exit;
  if (self->check_realtime)
    worker->run = _worker_run_checking_realtime;
  else if (self->check_iv_now)
    worker->run = _worker_run_checking_iv_now;
  else if (self->blocking_post)
    worker->run = _worker_run_using_blocking_posts;
  else
    worker->run = _worker_run_simple;

  return worker;
}

static TestThreadedSourceDriver *
test_threaded_sd_new(GlobalConfig *cfg, gboolean blocking_post)
{
  TestThreadedSourceDriver *self = g_new0(TestThreadedSourceDriver, 1);

  log_threaded_source_driver_init_instance(&self->super, cfg);

  self->super.super.super.super.init = test_threaded_source_driver_init_method;
  self->super.format_stats_key = _format_stats_key;
  self->super.super.super.super.generate_persist_name = _generate_persist_name;
  self->super.worker_construct = _construct_worker;

  self->blocking_post = blocking_post;

  return self;
}

static TestThreadedSourceDriver *
create_threaded_source(void)
{
  return test_threaded_sd_new(main_loop_get_current_config(main_loop), FALSE);
}

static TestThreadedSourceDriver *
create_threaded_source_blocking(void)
{
  return test_threaded_sd_new(main_loop_get_current_config(main_loop), TRUE);
}

static void
start_test_threaded_source(TestThreadedSourceDriver *s)
{
  cr_assert(log_pipe_pre_config_init(&s->super.super.super.super));
  cr_assert(log_pipe_init(&s->super.super.super.super));
  cr_assert(log_pipe_post_config_init(&s->super.super.super.super));
}

static void
request_exit_and_wait_for_stop(TestThreadedSourceDriver *s)
{
  main_loop_sync_worker_startup_and_teardown();
}

static void
_drop_msg(gpointer data)
{
  LogPathOptions options = LOG_PATH_OPTIONS_INIT;
  log_msg_drop(data, &options, AT_PROCESSED);
}

static void
destroy_test_threaded_source(TestThreadedSourceDriver *s)
{
  TestThreadedSourceDriver *self = (TestThreadedSourceDriver *) s;
  g_list_free_full(self->pending_msgs, _drop_msg);

  cr_assert(log_pipe_deinit(&s->super.super.super.super));
  log_pipe_unref(&s->super.super.super.super);
}

static void
setup(void)
{
  app_startup();
  main_loop = main_loop_get_instance();
  main_loop_init(main_loop, &main_loop_options);
  main_loop_worker_allocate_thread_space(1);
  main_loop_worker_finalize_thread_space();
}

static void
teardown(void)
{
  main_loop_deinit(main_loop);
  app_shutdown();
}

static void
_worker_run_using_blocking_posts(LogThreadedSourceWorker *s)
{
  TestThreadedSourceDriver *driver = (TestThreadedSourceDriver *) s->control;

  for (gint i = 0; i < driver->num_of_messages_to_generate; ++i)
    {
      LogMessage *msg = create_sample_message();
      log_threaded_source_worker_blocking_post(s, msg);
    }
}

static void
_worker_run_simple(LogThreadedSourceWorker *s)
{
  TestThreadedSourceDriver *driver = (TestThreadedSourceDriver *) s->control;

  for (gint i = 0; i < driver->num_of_messages_to_generate; ++i)
    {
      LogMessage *msg = create_sample_message();
      log_threaded_source_worker_post(s, msg);

      if (!log_threaded_source_worker_free_to_send(s))
        {
          driver->suspended = TRUE;
          break;
        }
    }
}

/* A worker that blocks without running an event loop: the time read after
 * the block must not be the one cached before it. */
static void
_worker_run_checking_realtime(LogThreadedSourceWorker *s)
{
  TestThreadedSourceDriver *driver = (TestThreadedSourceDriver *) s->control;
  struct timespec before, after;

  get_cached_realtime(&before);
  g_usleep(2000);
  get_cached_realtime(&after);
  driver->realtime_advanced = timespec_diff_nsec(&after, &before) > 0;
}

/* A worker that blocks without running an event loop: a message posted after
 * the block must not leave the time ivykis cached before it in place. */
static void
_worker_run_checking_iv_now(LogThreadedSourceWorker *s)
{
  TestThreadedSourceDriver *driver = (TestThreadedSourceDriver *) s->control;

  iv_validate_now();
  struct timespec before = iv_now;
  g_usleep(2000);
  log_threaded_source_worker_post(s, create_sample_message());
  iv_validate_now();
  driver->iv_now_advanced = timespec_diff_nsec(&iv_now, &before) > 0;
}

static void
_worker_request_exit(LogThreadedSourceWorker *s)
{
  TestThreadedSourceDriver *driver = (TestThreadedSourceDriver *) s->control;
  driver->exit_requested = TRUE;
}

static void
_do_not_ack_messages(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  TestThreadedSourceDriver *driver = (TestThreadedSourceDriver *) s;

  driver->pending_msgs = g_list_append(driver->pending_msgs, msg);
}

static void
_ack_pending_msgs(TestThreadedSourceDriver *self)
{
  /* detach first: the acks wake the worker, which appends to the field from its own thread */
  GList *pending_msgs = self->pending_msgs;
  self->pending_msgs = NULL;
  g_list_free_full(pending_msgs, _drop_msg);
}

TestSuite(logthrsourcedrv, .init = setup, .fini = teardown, .timeout = 10);

Test(logthrsourcedrv, test_threaded_source_blocking_post)
{
  TestThreadedSourceDriver *s = create_threaded_source_blocking();

  s->num_of_messages_to_generate = 10;

  start_test_threaded_source(s);
  request_exit_and_wait_for_stop(s);

  StatsCounterItem *recvd_messages = _get_source(s)->metrics.recvd_messages;
  cr_assert(eq(sz, stats_counter_get(recvd_messages), 10));
  cr_assert(s->exit_requested);

  destroy_test_threaded_source(s);
}

Test(logthrsourcedrv, test_threaded_source_worker_sees_the_time_advance_across_a_block)
{
  TestThreadedSourceDriver *s = create_threaded_source();
  s->check_realtime = TRUE;

  start_test_threaded_source(s);
  request_exit_and_wait_for_stop(s);

  cr_assert(s->realtime_advanced, "the realtime cache must be disabled in a worker without an event loop");

  destroy_test_threaded_source(s);
}

Test(logthrsourcedrv, test_threaded_source_post_refreshes_the_time_cached_by_ivykis)
{
  TestThreadedSourceDriver *s = create_threaded_source();
  s->check_iv_now = TRUE;

  start_test_threaded_source(s);
  request_exit_and_wait_for_stop(s);

  cr_assert(s->iv_now_advanced, "a post must refresh the time ivykis caches in a worker without an event loop");

  destroy_test_threaded_source(s);
}

Test(logthrsourcedrv, test_threaded_source_suspend)
{
  TestThreadedSourceDriver *s = create_threaded_source();

  s->num_of_messages_to_generate = 5;
  s->super.worker_options.super.init_window_size = 5;
  s->super.super.super.super.queue = _do_not_ack_messages;

  start_test_threaded_source(s);
  request_exit_and_wait_for_stop(s);

  StatsCounterItem *recvd_messages = _get_source(s)->metrics.recvd_messages;
  cr_assert(eq(sz, stats_counter_get(recvd_messages), 5));
  cr_assert(s->suspended);
  cr_assert(s->exit_requested);

  destroy_test_threaded_source(s);
}

Test(logthrsourcedrv, test_threaded_source_blocking_post_after_worker_restart)
{
  TestThreadedSourceDriver *s = create_threaded_source_blocking();

  s->num_of_messages_to_generate = 2;
  s->super.worker_options.super.init_window_size = 2;
  s->super.super.super.super.queue = _do_not_ack_messages;

  start_test_threaded_source(s);
  request_exit_and_wait_for_stop(s);

  StatsCounterItem *recvd_messages = _get_source(s)->metrics.recvd_messages;
  cr_assert(eq(sz, stats_counter_get(recvd_messages), 2));

  /* the worker restarts with its window exhausted, like a
   * reload_keep_alive source after a reload */
  StatsCounterItem *window_full_total = _get_source(s)->metrics.window_full_total;
  gsize window_full_before_restart = stats_counter_get(window_full_total);
  s->num_of_messages_to_generate = 1;
  cr_assert(log_pipe_post_config_init(&s->super.super.super.super));
  /* the acks must come after the restarted worker checked its window */
  while (stats_counter_get(window_full_total) == window_full_before_restart)
    g_usleep(1000);
  _ack_pending_msgs(s);
  request_exit_and_wait_for_stop(s);

  cr_assert(eq(sz, stats_counter_get(recvd_messages), 3));

  destroy_test_threaded_source(s);
}

Test(logthrsourcedrv, test_wait_for_exit_until_honours_fractional_seconds)
{
  gint64 start = g_get_monotonic_time();

  cr_assert_not(main_loop_worker_wait_for_exit_until(0.2));
  cr_assert(ge(i64, g_get_monotonic_time() - start, 150000));
}

static void
_quit_main_loop(gpointer user_data)
{
  iv_quit();
}

/* a sync call that is neither a reload nor a shutdown, e.g. a debugger attach */
Test(logthrsourcedrv, test_sync_call_outside_reload_reenables_worker_jobs)
{
  main_loop_worker_job_start();
  main_loop_worker_sync_call(_quit_main_loop, NULL);
  cr_assert(main_loop_worker_job_quit());

  main_loop_worker_job_complete();
  iv_main();

  cr_assert_not(main_loop_worker_job_quit());
}
