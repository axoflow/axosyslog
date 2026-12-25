/*
 * Copyright (c) 2008-2016 Balabit
 * Copyright (c) 2019 One Identity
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
#include "libtest/msg_parse_lib.h"
#include "libtest/queue_utils_lib.h"
#include "libtest/fake-time.h"

#include "logqueue.h"
#include "logqueue-fifo.h"
#include "logpipe.h"
#include "apphook.h"
#include "plugin.h"
#include "mainloop.h"
#include "mainloop-io-worker.h"
#include "timeutils/misc.h"
#include "stats/stats-cluster-single.h"

#include <stdlib.h>
#include <string.h>
#include <iv.h>
#include <iv_list.h>
#include <iv_thread.h>

#define OVERFLOW_SIZE 10000
#define FEEDERS 1
#define MESSAGES_PER_FEEDER 30000
#define MESSAGES_SUM (FEEDERS * MESSAGES_PER_FEEDER)
#define TEST_RUNS 10

GMutex tlock;
glong sum_time;

static gpointer
_threaded_feed(gpointer args)
{
  LogQueue *q = args;
  gint i;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *msg, *tmpl;
  struct timespec start, end;
  gint64 diff;

  iv_init();
  /* emulate main loop for LogQueue */
  main_loop_worker_thread_start(MLW_ASYNC_WORKER);

  tmpl = log_msg_new_empty();

  clock_gettime(CLOCK_MONOTONIC, &start);
  for (i = 0; i < MESSAGES_PER_FEEDER; i++)
    {
      msg = log_msg_clone_cow(tmpl, &path_options);
      log_msg_add_ack(msg, &path_options);
      msg->ack_func = test_ack;

      log_queue_push_tail(q, msg, &path_options);

      if ((i & 0xFF) == 0)
        main_loop_worker_invoke_batch_callbacks();
    }
  main_loop_worker_invoke_batch_callbacks();
  clock_gettime(CLOCK_MONOTONIC, &end);
  diff = timespec_diff_usec(&end, &start);
  g_mutex_lock(&tlock);
  sum_time += diff;
  g_mutex_unlock(&tlock);
  log_msg_unref(tmpl);
  main_loop_worker_thread_stop();
  iv_deinit();
  return NULL;
}

static gpointer
_threaded_consume(gpointer st)
{
  LogQueue *q = (LogQueue *) st;
  LogMessage *msg;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  gint msg_count = 0;

  iv_init();
  /* just to make sure time is properly cached */
  while (msg_count < MESSAGES_SUM)
    {
      gint slept = 0;
      msg = NULL;

      while((msg = log_queue_pop_head(q, &path_options)) == NULL)
        {
          struct timespec ns;

          /* sleep 1 msec */
          ns.tv_sec = 0;
          ns.tv_nsec = 1000000;
          nanosleep(&ns, NULL);
          slept++;
          if (slept > 10000)
            {
              /* slept for more than 10 seconds */
              fprintf(stderr, "The wait for messages took too much time, msg_count=%d\n", msg_count);
              return GUINT_TO_POINTER(1);
            }
        }

      log_msg_ack(msg, &path_options, AT_PROCESSED);
      log_msg_unref(msg);
      msg_count++;
    }

  iv_deinit();
  return NULL;
}

static gpointer
_output_thread(gpointer args)
{
  iv_init();
  main_loop_worker_thread_start(MLW_THREADED_OUTPUT_WORKER);
  struct timespec ns;

  /* sleep 1 msec */
  ns.tv_sec = 0;
  ns.tv_nsec = 1000000;
  nanosleep(&ns, NULL);
  main_loop_worker_thread_stop();
  iv_deinit();
  return NULL;
}


void
setup(void)
{
  app_startup();
  setenv("TZ", "CET", TRUE);
  tzset();
  configuration = cfg_new_snippet();
  configuration->stats_options.level = 1;
  cr_assert(cfg_init(configuration), "cfg_init failed!");
}

void
teardown(void)
{
  cfg_free(configuration);
  app_shutdown();
}

TestSuite(logqueue, .init = setup, .fini = teardown);

Test(logqueue, test_zero_diskbuf_and_normal_acks)
{
  LogQueue *q;
  gint i;

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  q = log_queue_fifo_new(OVERFLOW_SIZE, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);

  cr_assert(eq(i64, atomic_gssize_racy_get(&q->metrics.shared.queued_messages->value), 0));

  fed_messages = 0;
  acked_messages = 0;
  feed_some_messages(q, 1);
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.queued_messages), 1));
  cr_assert(ne(sz, stats_counter_get(q->metrics.shared.memory_usage), 0));
  gint size_when_single_msg = stats_counter_get(q->metrics.shared.memory_usage);

  for (i = 0; i < 10; i++)
    feed_some_messages(q, 10);

  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.queued_messages), 101));
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.memory_usage), 101*size_when_single_msg));

  send_some_messages(q, fed_messages, TRUE);

  cr_assert(eq(int, fed_messages, acked_messages),
            "did not receive enough acknowledgements: fed_messages=%d, acked_messages=%d",
            fed_messages, acked_messages);

  log_queue_unref(q);
}

Test(logqueue, test_zero_diskbuf_alternating_send_acks)
{
  LogQueue *q;
  gint i;

  q = log_queue_fifo_new(OVERFLOW_SIZE, NULL, STATS_LEVEL0, NULL, NULL);

  fed_messages = 0;
  acked_messages = 0;
  for (i = 0; i < 10; i++)
    {
      feed_some_messages(q, 10);
      send_some_messages(q, 10, TRUE);
    }

  cr_assert(eq(int, fed_messages, acked_messages),
            "did not receive enough acknowledgements: fed_messages=%d, acked_messages=%d",
            fed_messages, acked_messages);

  log_queue_unref(q);
}

Test(logqueue, test_with_threads)
{
  LogQueue *q;
  GThread *thread_feed[FEEDERS], *thread_consume;
  GThread *other_threads[FEEDERS];
  gint i, j;

  main_loop_worker_allocate_thread_space(FEEDERS * 2);
  main_loop_worker_finalize_thread_space();
  for (i = 0; i < TEST_RUNS; i++)
    {
      fprintf(stderr, "starting testrun: %d\n", i);
      q = log_queue_fifo_new(MESSAGES_SUM, NULL, STATS_LEVEL0, NULL, NULL);

      for (j = 0; j < FEEDERS; j++)
        {
          fprintf(stderr, "starting feed thread %d\n", j);
          other_threads[j] = g_thread_new(NULL, _output_thread, NULL);
          thread_feed[j] = g_thread_new(NULL, _threaded_feed, q);
        }

      thread_consume = g_thread_new(NULL, _threaded_consume, q);

      for (j = 0; j < FEEDERS; j++)
        {
          fprintf(stderr, "waiting for feed thread %d\n", j);
          g_thread_join(thread_feed[j]);
          g_thread_join(other_threads[j]);
        }
      g_thread_join(thread_consume);

      log_queue_unref(q);
    }
  fprintf(stderr, "Feed speed: %.2lf\n", (double) TEST_RUNS * MESSAGES_SUM * 1000000 / sum_time);
}

Test(logqueue, log_queue_fifo_rewind_all_and_memory_usage)
{
  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *q = log_queue_fifo_new(OVERFLOW_SIZE, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);

  feed_some_messages(q, 1);
  gint size_when_single_msg = stats_counter_get(q->metrics.shared.memory_usage);

  feed_some_messages(q, 9);
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.memory_usage), 10*size_when_single_msg));

  send_some_messages(q, 10, FALSE);
  /* messages are still in the backlog */
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.memory_usage), 10*size_when_single_msg));
  log_queue_rewind_backlog_all(q);
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.memory_usage), 10*size_when_single_msg));
  send_some_messages(q, 10, FALSE);
  log_queue_ack_backlog(q, 10);
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.memory_usage), 0));
  log_queue_unref(q);
}

Test(logqueue, log_queue_fifo_rewind_all_keeps_the_order_of_messages)
{
  LogQueue *q = log_queue_fifo_new(OVERFLOW_SIZE, NULL, STATS_LEVEL0, NULL, NULL);
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;

  for (gint i = 1; i <= 5; i++)
    {
      LogMessage *msg = log_msg_new_empty();
      msg->rcptid = i;
      log_queue_push_tail(q, msg, &path_options);
    }

  send_some_messages(q, 3, FALSE);
  log_queue_rewind_backlog_all(q);

  for (gint i = 1; i <= 5; i++)
    {
      LogMessage *msg = log_queue_pop_head(q, &path_options);
      cr_assert(eq(u64, msg->rcptid, i));
      log_msg_unref(msg);
    }

  log_queue_ack_backlog(q, 5);
  log_queue_unref(q);
}

Test(logqueue, log_queue_fifo_should_drop_only_non_flow_controlled_messages,
     .description = "Flow-controlled messages should never be dropped")
{
  LogPathOptions flow_controlled_path = LOG_PATH_OPTIONS_INIT;
  flow_controlled_path.flow_control_requested = TRUE;

  LogPathOptions non_flow_controlled_path = LOG_PATH_OPTIONS_INIT;
  non_flow_controlled_path.flow_control_requested = FALSE;

  gint fifo_size = 5;
  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *q = log_queue_fifo_new(fifo_size, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);

  fed_messages = 0;
  acked_messages = 0;
  feed_empty_messages(q, &flow_controlled_path, fifo_size);
  feed_empty_messages(q, &non_flow_controlled_path, fifo_size);

  feed_empty_messages(q, &non_flow_controlled_path, 1);
  feed_empty_messages(q, &flow_controlled_path, fifo_size);
  feed_empty_messages(q, &non_flow_controlled_path, 2);
  feed_empty_messages(q, &flow_controlled_path, fifo_size);

  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.dropped_messages), 3));

  gint queued_messages = stats_counter_get(q->metrics.shared.queued_messages);
  send_some_messages(q, queued_messages, TRUE);

  cr_assert(eq(int, fed_messages, acked_messages),
            "did not receive enough acknowledgements: fed_messages=%d, acked_messages=%d",
            fed_messages, acked_messages);

  log_queue_unref(q);
}

static gpointer
_flow_control_feed_thread(gpointer args)
{
  LogQueue *q = args;
  gint fifo_size = 5;
  LogPathOptions flow_controlled_path = LOG_PATH_OPTIONS_INIT;
  flow_controlled_path.flow_control_requested = TRUE;

  LogPathOptions non_flow_controlled_path = LOG_PATH_OPTIONS_INIT;
  non_flow_controlled_path.flow_control_requested = FALSE;

  iv_init();

  main_loop_worker_thread_start(MLW_ASYNC_WORKER);

  fed_messages = 0;
  acked_messages = 0;
  feed_empty_messages(q, &flow_controlled_path, fifo_size);
  feed_empty_messages(q, &non_flow_controlled_path, fifo_size);

  feed_empty_messages(q, &non_flow_controlled_path, 1);
  feed_empty_messages(q, &flow_controlled_path, fifo_size);
  feed_empty_messages(q, &non_flow_controlled_path, 2);
  feed_empty_messages(q, &flow_controlled_path, fifo_size);

  main_loop_worker_invoke_batch_callbacks();
  main_loop_worker_thread_stop();
  iv_deinit();
  return NULL;
}

Test(logqueue, log_queue_fifo_should_drop_only_non_flow_controlled_messages_threaded,
     .description = "Flow-controlled messages should never be dropped (using input queues with threads")
{
  gint fifo_size = 5;

  main_loop_worker_allocate_thread_space(1);
  main_loop_worker_finalize_thread_space();

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *q = log_queue_fifo_new(fifo_size, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);

  GThread *thread = g_thread_new(NULL, _flow_control_feed_thread, q);
  g_thread_join(thread);

  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.dropped_messages), 3));

  gint queued_messages = stats_counter_get(q->metrics.shared.queued_messages);
  send_some_messages(q, queued_messages, TRUE);

  cr_assert(eq(int, fed_messages, acked_messages),
            "did not receive enough acknowledgements: fed_messages=%d, acked_messages=%d",
            fed_messages, acked_messages);

  log_queue_unref(q);
}

static gint queued_before_flush_len, queued_at_flush_len, queued_after_flush_len;

static gpointer
_long_input_queue_feed_thread(gpointer args)
{
  LogQueue *q = args;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.ack_needed = TRUE;

  iv_init();
  main_loop_worker_thread_start(MLW_ASYNC_WORKER);

  fed_messages = 0;
  acked_messages = 0;
  feed_empty_messages(q, &path_options, 1023);
  queued_before_flush_len = stats_counter_get(q->metrics.shared.queued_messages);
  feed_empty_messages(q, &path_options, 1);
  queued_at_flush_len = stats_counter_get(q->metrics.shared.queued_messages);
  feed_empty_messages(q, &path_options, 10);
  queued_after_flush_len = stats_counter_get(q->metrics.shared.queued_messages);

  main_loop_worker_invoke_batch_callbacks();
  main_loop_worker_thread_stop();
  iv_deinit();
  return NULL;
}

Test(logqueue, log_queue_fifo_flushes_long_input_queues)
{
  main_loop_worker_allocate_thread_space(1);
  main_loop_worker_finalize_thread_space();

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *q = log_queue_fifo_new(OVERFLOW_SIZE, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);

  GThread *thread = g_thread_new(NULL, _long_input_queue_feed_thread, q);
  g_thread_join(thread);

  cr_assert(eq(int, queued_before_flush_len, 0), "the input queue is not propagated before it gets long");
  cr_assert(eq(int, queued_at_flush_len, 1024),
            "a long input queue is propagated without waiting for the batch to end");
  cr_assert(eq(int, queued_after_flush_len, 1024));
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.queued_messages), 1034));

  send_some_messages(q, 1034, TRUE);
  cr_assert(eq(int, fed_messages, acked_messages),
            "did not receive enough acknowledgements: fed_messages=%d, acked_messages=%d",
            fed_messages, acked_messages);

  log_queue_unref(q);
}

Test(logqueue, log_queue_fifo_multiple_queues)
{
  const gint fifo_size = 1;
  LogPathOptions options = LOG_PATH_OPTIONS_INIT;

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  stats_cluster_key_builder_add_label(queue_sck_builder, stats_cluster_label("log_queue_fifo_multiple_queues", "1"));
  LogQueue *queue_1 = log_queue_fifo_new(fifo_size, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);
  queue_sck_builder = stats_cluster_key_builder_new();
  stats_cluster_key_builder_add_label(queue_sck_builder, stats_cluster_label("log_queue_fifo_multiple_queues", "2"));
  LogQueue *queue_2 = log_queue_fifo_new(fifo_size, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);

  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 0));


  log_queue_push_tail(queue_1, log_msg_new_empty(), &options);
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 0));

  log_queue_push_tail(queue_2, log_msg_new_empty(), &options);
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 2));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 2));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 1));

  log_queue_unref(queue_1);

  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 1));

  stats_cluster_key_builder_free(queue_sck_builder);
  queue_sck_builder = stats_cluster_key_builder_new();
  stats_cluster_key_builder_add_label(queue_sck_builder, stats_cluster_label("queue", "1"));
  queue_1 = log_queue_fifo_new(fifo_size, NULL, STATS_LEVEL0, driver_sck_builder, queue_sck_builder);

  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 1));

  log_queue_unref(queue_2);

  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 0));

  log_queue_unref(queue_1);

  stats_cluster_key_builder_free(queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
}

#define START_TIME 1700000000
#define DELAY_MSEC 5000

static LogQueue *
_create_delayed_queue(void)
{
  LogQueue *q = log_queue_fifo_new(OVERFLOW_SIZE, NULL, STATS_LEVEL0, NULL, NULL);
  log_queue_set_delay(q, DELAY_MSEC);
  fake_time(START_TIME);
  return q;
}

static void
_assert_delayed(LogQueue *q, gint expected_timeout)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  gint timeout = 0;

  cr_assert_not(log_queue_check_items(q, &timeout, NULL, NULL, NULL));
  cr_assert(eq(int, timeout, expected_timeout));
  cr_assert(zero(ptr, log_queue_pop_head(q, &path_options)));
  cr_assert(zero(ptr, log_queue_pop_head_ignore_throttle(q, &path_options)));
}

static void
_assert_available(LogQueue *q, guint64 expected_rcptid)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  gint timeout = 0;

  cr_assert(log_queue_check_items(q, &timeout, NULL, NULL, NULL));
  cr_assert(eq(int, timeout, 0));
  LogMessage *msg = log_queue_pop_head(q, &path_options);
  cr_assert(not(zero(ptr, msg)));
  cr_assert(eq(u64, msg->rcptid, expected_rcptid));
  log_msg_unref(msg);
}

static void
_push_message(LogQueue *q, guint64 rcptid)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  LogMessage *msg = log_msg_new_empty();

  msg->rcptid = rcptid;
  log_queue_push_tail(q, msg, &path_options);
}

Test(logqueue, delayed_messages_are_available_later)
{
  LogQueue *q = _create_delayed_queue();

  _push_message(q, 1);
  _assert_delayed(q, 5000);
  fake_time_add(2);
  _push_message(q, 2);
  _assert_delayed(q, 3000);

  fake_time_add(3);
  _assert_available(q, 1);
  _assert_delayed(q, 2000);

  /* the ones that were already sent don't have to wait again */
  log_queue_rewind_backlog(q, 1);
  _assert_available(q, 1);
  _assert_delayed(q, 2000);

  fake_time_add(2);
  _assert_available(q, 2);

  log_queue_ack_backlog(q, 2);
  log_queue_unref(q);
}

Test(logqueue, delay_does_not_depend_on_the_receive_timestamp)
{
  LogQueue *q = _create_delayed_queue();
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;

  for (gint difference = -3600; difference <= 3600; difference += 7200)
    {
      LogMessage *msg = log_msg_new_empty();
      msg->timestamps[LM_TS_RECVD].ut_sec += difference;
      log_queue_push_tail(q, msg, &path_options);

      _assert_delayed(q, 5000);
      fake_time_add(5);
      _assert_available(q, 0);
    }

  log_queue_ack_backlog(q, 2);
  log_queue_unref(q);
}

Test(logqueue, delayed_queue_does_not_change_the_message_of_others)
{
  LogQueue *q = _create_delayed_queue();
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *msg = log_msg_new_empty();

  acked_messages = 0;
  msg->ack_func = test_ack;
  log_msg_write_protect(msg);
  log_msg_add_ack(msg, &path_options);
  log_queue_push_tail(q, log_msg_ref(msg), &path_options);
  cr_assert_not(unix_time_is_set(&msg->timestamps[LM_TS_PROCESSED]));

  fake_time_add(5);
  _assert_available(q, 0);
  cr_assert(eq(int, acked_messages, 0));
  log_queue_ack_backlog(q, 1);
  cr_assert(eq(int, acked_messages, 1));

  log_msg_unref(msg);
  log_queue_unref(q);
}

Test(logqueue, delayed_messages_are_not_stuck_if_the_clock_is_set_back)
{
  LogQueue *q = _create_delayed_queue();

  _push_message(q, 1);
  fake_time_add(-3600);
  _assert_available(q, 1);

  _push_message(q, 2);
  _assert_delayed(q, 5000);

  /* it's not worth sending it early because of this */
  fake_time_add(-1);
  _assert_delayed(q, 6000);

  log_queue_ack_backlog(q, 1);
  log_queue_unref(q);
}

Test(logqueue, delay_can_be_changed_while_there_are_messages_in_the_queue)
{
  LogQueue *q = _create_delayed_queue();

  log_queue_set_delay(q, 0);
  _push_message(q, 1);
  log_queue_set_delay(q, DELAY_MSEC);
  _assert_delayed(q, 5000);
  log_queue_set_delay(q, 0);
  _assert_available(q, 1);

  log_queue_ack_backlog(q, 1);
  log_queue_unref(q);
}

Test(logqueue, delay_works_along_with_throttle)
{
  LogQueue *q = _create_delayed_queue();
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  log_queue_set_throttle(q, 1);
  _push_message(q, 1);
  _push_message(q, 2);
  _assert_delayed(q, 5000);

  fake_time_add(5);
  _assert_available(q, 1);
  cr_assert(zero(ptr, log_queue_pop_head(q, &path_options)));

  log_queue_ack_backlog(q, 1);
  log_queue_unref(q);
}
