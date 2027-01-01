/*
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
#include "libtest/grab-logging.h"
#include "libtest/stopwatch.h"
#include "libtest/cr_template.h"

#include "logthrdest/logthrdestdrv.h"
#include "mainloop-worker.h"
#include "apphook.h"

typedef struct TestThreadedDestDriver
{
  LogThreadedDestDriver super;
  gint connect_counter;
  gint insert_counter;
  gint flush_counter;
  gint failure_counter;
  gint prev_flush_size;
  gint flush_size;
} TestThreadedDestDriver;

static const gchar *
_generate_persist_name(const LogPipe *s)
{
  return "persist-name";
}

static const gchar *
_format_stats_key(LogThreadedDestDriver *s, StatsClusterKeyBuilder *kb)
{
  stats_cluster_key_builder_add_legacy_label(kb, stats_cluster_label("driver", "stats-name"));
  return NULL;
}

static gboolean
_connect_success(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->connect_counter++;
  return TRUE;
}

static TestThreadedDestDriver *
test_threaded_dd_new(GlobalConfig *cfg)
{
  TestThreadedDestDriver *self = g_new0(TestThreadedDestDriver, 1);
  log_threaded_dest_driver_init_instance(&self->super, cfg);
  self->super.super.super.super.generate_persist_name = _generate_persist_name;
  self->super.format_stats_key = _format_stats_key;

  self->super.worker.connect = _connect_success;
  /* the insert function will be initialized explicitly in testcases */
  self->super.worker.insert = NULL;
  self->super.batch_timeout = 0;
  self->super.batch_lines = 0;
  return self;
}

/* spins maximum about 10 seconds, if you need more time, increase the loop counter */

#define MAX_SPIN_ITERATIONS 10000

static void
_sleep_msec(long msec)
{
  struct timespec sleep_time = { msec / 1000, (msec % 1000) * 1000000 };
  nanosleep(&sleep_time, NULL);
}

static void
_spin_for_counter_value(StatsCounterItem *counter, gssize expected_value)
{
  gssize value = stats_counter_get(counter);
  gint c = 0;

  while (value != expected_value && c < MAX_SPIN_ITERATIONS)
    {
      value = stats_counter_get(counter);
      _sleep_msec(1);
      c++;
    }
  cr_assert(eq(i64, expected_value, value),
            "counter did not reach the expected value after %d seconds, "
            "expected_value=%" G_GSSIZE_FORMAT ", value=%" G_GSSIZE_FORMAT,
            MAX_SPIN_ITERATIONS / 1000, expected_value, value);
}

static void
_generate_messages(TestThreadedDestDriver *dd, gint n, gboolean local)
{
  LogMessage *msg;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  gchar buf[32];

  for (gint i = 0; i < n; i++)
    {
      msg = create_sample_message();

      g_snprintf(buf, sizeof(buf), "%d", i);
      log_msg_set_value(msg, LM_V_PID, buf, -1);
      if (local)
        msg->flags |= LF_LOCAL;
      else
        msg->flags &= ~LF_LOCAL;

      log_pipe_queue(&dd->super.super.super.super, msg, &path_options);
    }
}

static void
_generate_messages_and_wait_for_processing(TestThreadedDestDriver *dd, gint n, StatsCounterItem *counter)
{
  _generate_messages(dd, n, TRUE);
  _spin_for_counter_value(counter, n);
}

static void
_generate_message_and_wait_for_processing(TestThreadedDestDriver *dd, StatsCounterItem *counter)
{
  _generate_messages_and_wait_for_processing(dd, 1, counter);
}

TestThreadedDestDriver *dd;
MainLoop *main_loop;

static void
_setup_dd(void)
{
  dd = test_threaded_dd_new(main_loop_get_current_config(main_loop));

  cr_assert(log_pipe_pre_config_init(&dd->super.super.super.super));
  cr_assert(log_pipe_init(&dd->super.super.super.super));
  cr_assert(log_pipe_post_config_init(&dd->super.super.super.super));
}

static void
_teardown_dd(void)
{
  main_loop_sync_worker_startup_and_teardown();
  log_pipe_deinit(&dd->super.super.super.super);
  log_pipe_unref(&dd->super.super.super.super);
}

static LogThreadedResult
_insert_single_message_success(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  cr_expect(ne(i32, self->super.worker.instance.seq_num, 0));
  return LTR_SUCCESS;
}

Test(logthrdestdrv, driver_can_be_instantiated_and_one_message_is_properly_processed)
{
  dd->super.worker.insert = _insert_single_message_success;

  _generate_message_and_wait_for_processing(dd, dd->super.metrics.written_messages);
  cr_assert(eq(int, dd->insert_counter, 1),
            "insert()-ed message count expected to match the amount generated, found %d", dd->insert_counter);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 2),
            "seq_num expected to be 1 larger than the amount of messages generated, found %d", dd->super.shared_seq_num);
}

static LogThreadedResult
_insert_single_message_with_zero_seq_num(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  cr_expect(eq(i32, self->super.worker.instance.seq_num, 0));
  return LTR_SUCCESS;
}

Test(logthrdestdrv, non_local_messages_dont_increment_seq_num)
{
  dd->super.worker.insert = _insert_single_message_with_zero_seq_num;

  _generate_messages(dd, 1, FALSE);
  _spin_for_counter_value(dd->super.metrics.written_messages, 1);
  cr_assert(eq(int, dd->insert_counter, 1),
            "insert()-ed message count expected to match the amount generated, found %d", dd->insert_counter);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 1),
            "seq_num expected to be unchanged while non-local messages get derilered, found %d, expected: %d",
            dd->super.shared_seq_num, 1);
}

static LogThreadedResult
_insert_single_message_drop(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  return LTR_DROP;
}

Test(logthrdestdrv, message_drops_are_accounted_in_the_drop_counter_and_are_reported_properly)
{
  dd->super.worker.insert = _insert_single_message_drop;

  start_grabbing_messages();
  _generate_message_and_wait_for_processing(dd, dd->super.metrics.dropped_messages);
  cr_assert(eq(int, dd->insert_counter, 1),
            "insert()-ed message count expected to match the amount generated, found %d", dd->insert_counter);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 1));
  cr_assert(eq(i32, dd->super.shared_seq_num, 2),
            "seq_num expected to be 1 larger than the amount of messages generated, found %d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("dropped while sending");
}

static LogThreadedResult
_insert_single_message_connection_failure(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  if (self->insert_counter++ < 10)
    return LTR_NOT_CONNECTED;
  return LTR_SUCCESS;
}

Test(logthrdestdrv, connection_failure_is_considered_an_error_and_retried_indefinitely)
{
  dd->super.worker.insert = _insert_single_message_connection_failure;
  dd->super.worker.instance.time_reopen = 0;

  start_grabbing_messages();
  _generate_message_and_wait_for_processing(dd, dd->super.metrics.written_messages);
  cr_assert(eq(int, dd->insert_counter, 11),
            "insert() invocations expected to match 11 (10 failed and 1 successul) attempts, found %d", dd->insert_counter);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 12),
            "seq_num expected to be 1 larger than the number of insert attempts, found %d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("Server disconnected");
}

static LogThreadedResult
_insert_single_message_error_until_drop(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  return LTR_ERROR;
}

Test(logthrdestdrv, error_result_retries_sending_retry_max_times_and_then_drops)
{
  dd->super.worker.insert = _insert_single_message_error_until_drop;
  dd->super.worker.instance.time_reopen = 0;
  dd->super.retries_on_error_max = 5;

  start_grabbing_messages();
  _generate_message_and_wait_for_processing(dd, dd->super.metrics.dropped_messages);
  cr_assert(eq(int, dd->insert_counter, 5),
            "insert() invocations expected to match the number of retry attempts, found %d", dd->insert_counter);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 1));
  cr_assert(eq(i32, dd->super.shared_seq_num, 6),
            "seq_num expected to be 1 larger than the number of insert attempts, found %d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("Error occurred while");
  assert_grabbed_log_contains("Multiple failures while sending");
}

static LogThreadedResult
_insert_single_message_error_until_successful(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  if (self->insert_counter++ < 4)
    return LTR_ERROR;
  return LTR_SUCCESS;
}

Test(logthrdestdrv, error_result_retries_sending_retry_max_times_and_then_accepts)
{
  dd->super.worker.insert = _insert_single_message_error_until_successful;
  dd->super.worker.instance.time_reopen = 0;
  dd->super.retries_on_error_max = 5;

  start_grabbing_messages();
  _generate_message_and_wait_for_processing(dd, dd->super.metrics.written_messages);
  cr_assert(eq(int, dd->insert_counter, 5),
            "insert() invocations expected to match the number of failed (4) plus the number of successful (1) attempts, found %d",
            dd->insert_counter);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 1));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 6),
            "seq_num expected to be 1 larger than the number of insert attempts, found %d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("Error occurred while");
}

static LogThreadedResult
_insert_batched_message_success(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  if (self->super.worker.instance.batch_size < s->batch_lines)
    return LTR_QUEUED;

  self->flush_size += self->super.worker.instance.batch_size;
  return LTR_SUCCESS;
}

static LogThreadedResult
_flush_batched_message_success(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->flush_counter++;
  self->flush_size += self->super.worker.instance.batch_size;
  return LTR_SUCCESS;
}

Test(logthrdestdrv, batched_set_of_messages_are_successfully_delivered)
{
  dd->super.worker.insert = _insert_batched_message_success;
  dd->super.worker.flush = _flush_batched_message_success;
  dd->super.batch_lines = 5;

  _generate_messages_and_wait_for_processing(dd, 10, dd->super.metrics.written_messages);
  cr_assert(eq(int, dd->insert_counter, 10),
            "insert() invocations expected to match the number of messages generated, found %d", dd->insert_counter);
  cr_assert(eq(int, dd->flush_size, 10),
            "flush_size expected to match the number of messages generated, found %d", dd->flush_size);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 11),
            "seq_num expected to be 1 larger than the number of insert attempts, found %d", dd->super.shared_seq_num);
}

static LogThreadedResult
_insert_batched_message_drop(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  if (self->super.worker.instance.batch_size < s->batch_lines)
    return LTR_QUEUED;

  self->flush_size += self->super.worker.instance.batch_size;
  return LTR_DROP;
}

static LogThreadedResult
_flush_batched_message_drop(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->flush_counter++;
  self->flush_size += self->super.worker.instance.batch_size;
  return LTR_DROP;
}

Test(logthrdestdrv, batched_set_of_messages_are_dropped_as_a_whole)
{
  dd->super.worker.insert = _insert_batched_message_drop;
  dd->super.worker.flush = _flush_batched_message_drop;
  dd->super.worker.instance.time_reopen = 0;

  start_grabbing_messages();
  _generate_messages_and_wait_for_processing(dd, 10, dd->super.metrics.dropped_messages);
  cr_assert(eq(int, dd->insert_counter, 10));
  cr_assert(eq(int, dd->flush_size, 10));

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 11), "%d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("dropped while sending message");
}

static inline void
_expect_batch_size_remains_the_same_across_retries(TestThreadedDestDriver *self)
{
  if (self->super.worker.instance.retries_on_error_counter > 0)
    {
      cr_expect(eq(int, self->super.worker.instance.batch_size, self->prev_flush_size),
                "batch_size has to remain the same across retries, batch_size=%d, prev_flush_size=%d",
                self->super.worker.instance.batch_size, self->prev_flush_size);
    }
  else
    self->prev_flush_size = self->super.worker.instance.batch_size;
}

static LogThreadedResult
_insert_batched_message_error_drop(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  if (self->super.worker.instance.batch_size < s->batch_lines)
    return LTR_QUEUED;

  self->flush_size += self->super.worker.instance.batch_size;
  _expect_batch_size_remains_the_same_across_retries(self);
  return LTR_ERROR;
}

static LogThreadedResult
_flush_batched_message_error_drop(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->flush_size += self->super.worker.instance.batch_size;
  _expect_batch_size_remains_the_same_across_retries(self);
  /* see the note in logthrdestdrv.c:_perform_flush() */
  if (self->super.worker.instance.batch_size == 0)
    return LTR_SUCCESS;

  return LTR_ERROR;
}

Test(logthrdestdrv,
     when_batched_set_of_messages_result_in_error_the_entire_batch_is_attempted_again_retry_count_times_and_then_dropped)
{
  dd->super.worker.insert = _insert_batched_message_error_drop;
  dd->super.worker.flush = _flush_batched_message_error_drop;
  dd->super.worker.instance.time_reopen = 0;
  dd->super.retries_on_error_max = 5;

  start_grabbing_messages();
  _generate_messages_and_wait_for_processing(dd, 10, dd->super.metrics.dropped_messages);

  cr_assert(eq(int, dd->insert_counter, dd->super.retries_on_error_max * 10),
            "not all messages were attempted %d times, insert_counter=%d", dd->super.retries_on_error_max, dd->insert_counter);
  cr_assert(eq(int, dd->flush_size, dd->super.retries_on_error_max * 10),
            "not all messages were flushed %d times, flush_size=%d", dd->super.retries_on_error_max, dd->flush_size);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, dd->super.retries_on_error_max * 10 + 1),
            "seq_num needs to be one larger than the number of insert attempts, found %d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("Error occurred while");
  assert_grabbed_log_contains("Multiple failures while sending");
}

/*
 * This testcase would try every message twice and fail and then be
 * successful at the third attempt.
 */

#define FAILING_ATTEMPTS_DROP 2

static inline LogThreadedResult
_inject_error_a_few_times(TestThreadedDestDriver *self)
{
  if (self->super.worker.instance.retries_on_error_counter >= FAILING_ATTEMPTS_DROP)
    return LTR_SUCCESS;
  else
    return LTR_ERROR;
}

static LogThreadedResult
_insert_batched_message_error_success(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  if (self->super.worker.instance.batch_size < s->batch_lines)
    return LTR_QUEUED;

  self->flush_size += self->super.worker.instance.batch_size;
  _expect_batch_size_remains_the_same_across_retries(self);
  return _inject_error_a_few_times(self);
}

static LogThreadedResult
_flush_batched_message_error_success(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->flush_size += self->super.worker.instance.batch_size;
  _expect_batch_size_remains_the_same_across_retries(self);

  /* see the note in logthrdestdrv.c:_perform_flush() */
  if (self->super.worker.instance.batch_size == 0)
    return LTR_SUCCESS;

  return _inject_error_a_few_times(self);
}

Test(logthrdestdrv,
     when_batched_set_of_messages_result_in_error_the_entire_batch_is_attempted_again_and_then_successfully_delivered)
{
  gint total_attempts = FAILING_ATTEMPTS_DROP + 1;

  dd->super.worker.insert = _insert_batched_message_error_success;
  dd->super.worker.flush = _flush_batched_message_error_success;
  dd->super.worker.instance.time_reopen = 0;
  dd->super.retries_on_error_max = 5;

  start_grabbing_messages();
  _generate_messages_and_wait_for_processing(dd, 10, dd->super.metrics.written_messages);

  cr_assert(eq(int, dd->insert_counter, total_attempts * 10),
            "not all messages were attempted %d times, insert_counter=%d", total_attempts, dd->insert_counter);
  cr_assert(eq(int, dd->flush_size, total_attempts * 10),
            "not all messages were flushed %d times, flush_size=%d", total_attempts, dd->flush_size);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, total_attempts * 10 + 1), "%d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("Error occurred while");
}

/*
 * This testcase would try every message twice and fail and then be
 * successful at the third attempt.
 */

#define FAILING_ATTEMPTS_NOTCONN 20

static inline LogThreadedResult
_inject_not_connected_a_few_times(TestThreadedDestDriver *self)
{
  if (self->failure_counter++ >= FAILING_ATTEMPTS_NOTCONN)
    {
      self->failure_counter = 0;
      return LTR_SUCCESS;
    }
  else
    return LTR_NOT_CONNECTED;
}

static LogThreadedResult
_insert_batched_message_not_connected(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  if (self->super.worker.instance.batch_size < s->batch_lines)
    return LTR_QUEUED;

  self->flush_size += self->super.worker.instance.batch_size;
  _expect_batch_size_remains_the_same_across_retries(self);
  return _inject_not_connected_a_few_times(self);
}

static LogThreadedResult
_flush_batched_message_not_connected(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->flush_size += self->super.worker.instance.batch_size;
  _expect_batch_size_remains_the_same_across_retries(self);

  /* see the note in logthrdestdrv.c:_perform_flush() */
  if (self->super.worker.instance.batch_size == 0)
    return LTR_SUCCESS;

  return _inject_not_connected_a_few_times(self);
}

Test(logthrdestdrv,
     when_batched_set_of_messages_result_in_not_connected_the_entire_batch_is_attempted_again_and_then_successfully_delivered)
{
  gint total_attempts = FAILING_ATTEMPTS_NOTCONN + 1;

  dd->super.worker.insert = _insert_batched_message_not_connected;
  dd->super.worker.flush = _flush_batched_message_not_connected;
  dd->super.worker.instance.time_reopen = 0;
  dd->super.retries_on_error_max = 5;

  start_grabbing_messages();
  _generate_messages_and_wait_for_processing(dd, 10, dd->super.metrics.written_messages);

  cr_assert(eq(int, dd->insert_counter, total_attempts * 10),
            "not all messages were attempted %d times, insert_counter=%d", total_attempts, dd->insert_counter);
  cr_assert(eq(int, dd->flush_size, total_attempts * 10),
            "not all messages were flushed %d times, flush_size=%d", total_attempts, dd->flush_size);

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, total_attempts * 10 + 1), "%d", dd->super.shared_seq_num);
  assert_grabbed_log_contains("Server disconnected");
}

Test(logthrdestdrv, throttle_is_applied_to_delivery_and_causes_flush_to_be_called_more_often)
{
  /* 3 messages per second, we need to set this explicitly on the queue as it has already been initialized */
  log_queue_set_throttle(dd->super.worker.instance.queue, 3);
  dd->super.worker.insert = _insert_batched_message_success;
  dd->super.worker.flush = _flush_batched_message_success;
  dd->super.batch_lines = 5;

  start_stopwatch();
  _generate_messages_and_wait_for_processing(dd, 20, dd->super.metrics.written_messages);
  guint64 time_msec = stop_stopwatch_and_get_result();

  /* NOTE: initially we send a bucket worth of messages, and then pace out
   * the remaining 6 buckets 1sec apart */

  cr_assert(gt(u64, time_msec, 5000000));
  cr_assert(eq(int, dd->insert_counter, 20));
  cr_assert(eq(int, dd->flush_size, 20));
  cr_assert(gt(int, dd->flush_counter, 3));

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 20));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 20));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 21), "%d", dd->super.shared_seq_num);
}

Test(logthrdestdrv, batch_timeout_delays_flush_to_the_specified_interval)
{
  /* 3 messages per second, we need to set this explicitly on the queue as it has already been initialized */
  dd->super.worker.insert = _insert_batched_message_success;
  dd->super.worker.flush = _flush_batched_message_success;
  dd->super.batch_lines = 5;
  dd->super.batch_timeout = 1000;

  start_stopwatch();
  _generate_messages(dd, 2, TRUE);
  gint flush_counter = dd->flush_counter;
  guint64 initial_feed_time = stop_stopwatch_and_get_result();

  /* NOTE: this is a racy check. The rationale that this should be safe:
   *  - we've set batch_timeout to 1 second
   *  - the sending of two messages to the thread shouldn't take this much
   *  - we only assert on the flush counter if this assertion does not fail
   *
   * if we need, we can always increase flush-timeout() if for some reason 1
   * seconds wouldn't be enough time to do this validation.
   */
  cr_assert(lt(u64, initial_feed_time, 1000000),
            "The initial feeding took more than batch_timeout(), e.g. 1 seconds. "
            "We can't validate that no flush happened in this period, check the "
            "comment above this assert for more information. initial_feed_time=%"
            G_GUINT64_FORMAT, initial_feed_time);

  cr_assert(eq(int, flush_counter, 0),
            "Although the flush time has not yet elapsed, "
            "flush_counter is not zero, flush_counter=%d, initial_feed_time=%"
            G_GUINT64_FORMAT, flush_counter, initial_feed_time);
  _spin_for_counter_value(dd->super.metrics.written_messages, 2);

  cr_assert(eq(int, dd->flush_size, 2));
  cr_assert(eq(int, dd->flush_counter, 1));
}

Test(logthrdestdrv, batch_timeout_limits_flush_frequency)
{
  /* 3 messages per second, we need to set this explicitly on the queue as it has already been initialized */
  dd->super.worker.insert = _insert_batched_message_success;
  dd->super.worker.flush = _flush_batched_message_success;
  dd->super.batch_lines = 5;
  dd->super.batch_timeout = 1000;

  for (gint i = 0; i < 5; i++)
    {
      gint flush_counter;

      start_stopwatch();
      _generate_messages(dd, 2, TRUE);
      _sleep_msec(100);
      flush_counter = dd->flush_counter;
      guint64 initial_feed_time = stop_stopwatch_and_get_result();

      /* NOTE: the same rationale applies to this assert than in
       * batch_timeout_delays_flush_to_the_specified_interval() */

      cr_assert(lt(u64, initial_feed_time, 1000000),
                "The initial feeding took more than batch_timeout(), e.g. 1 seconds. "
                "We can't validate that no flush happened in this period, check the "
                "comment above this assert for more information. initial_feed_time=%"
                G_GUINT64_FORMAT, initial_feed_time);
      cr_assert(eq(int, flush_counter, i),
                "Although the flush time has not yet elapsed, flush_counter has already changed"
                "flush_counter=%d, expected %d, initial_feed_time=%" G_GUINT64_FORMAT,
                dd->flush_counter, i, initial_feed_time);

      /* force batch_timeout() to elapse, give some time to the thread to flush */
      _sleep_msec(1200);
      cr_assert(eq(int, dd->flush_counter, i + 1),
                "The flush time has now been forcibly spent, but the flush has not happened as expected."
                "flush_counter=%d, expected %d", dd->flush_counter, i + 1);
    }
  cr_assert(eq(int, dd->flush_size, 10));
}

static gboolean
_connect_failure(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->connect_counter++;
  if (self->connect_counter > 10)
    return TRUE;
  return FALSE;
}

Test(logthrdestdrv, test_connect_failure_kicks_in_suspend_retry_logic_which_keeps_reconnecting_until_successful)
{
  /* the dd created by setup() is not good for us */
  _teardown_dd();

  /* we are asserting on a debug message */
  debug_flag = TRUE;
  start_grabbing_messages();
  dd = test_threaded_dd_new(main_loop_get_current_config(main_loop));

  dd->super.worker.connect = _connect_failure;
  dd->super.worker.insert = _insert_single_message_success;
  dd->super.time_reopen = 0;
  cr_assert(log_pipe_init(&dd->super.super.super.super));
  cr_assert(log_pipe_post_config_init(&dd->super.super.super.super));

  _generate_message_and_wait_for_processing(dd, dd->super.metrics.written_messages);
  cr_assert(eq(int, dd->connect_counter, 11), "%d", dd->connect_counter);
  assert_grabbed_log_contains("Error establishing connection to server");
}

/* we batch 5 messages but then flush them only one-by-one */
static LogThreadedResult
_insert_explicit_acks_message_success(LogThreadedDestDriver *s, LogMessage *msg)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->insert_counter++;
  if (self->super.worker.instance.batch_size < s->batch_lines)
    return LTR_QUEUED;

  self->flush_size += 1;
  log_threaded_dest_worker_ack_messages(&s->worker.instance, 1);
  return LTR_EXPLICIT_ACK_MGMT;
}

static LogThreadedResult
_flush_explicit_acks_message_success(LogThreadedDestDriver *s)
{
  TestThreadedDestDriver *self = (TestThreadedDestDriver *) s;

  self->flush_size += 1;
  log_threaded_dest_worker_ack_messages(&s->worker.instance, 1);
  return LTR_EXPLICIT_ACK_MGMT;
}

Test(logthrdestdrv, test_explicit_ack_accept)
{
  dd->super.worker.insert = _insert_explicit_acks_message_success;
  dd->super.worker.flush = _flush_explicit_acks_message_success;
  dd->super.batch_lines = 5;

  _generate_messages_and_wait_for_processing(dd, 10, dd->super.metrics.written_messages);
  cr_assert(eq(int, dd->insert_counter, 10), "%d", dd->insert_counter);
  cr_assert(eq(int, dd->flush_size, 10));

  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.processed_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.written_messages), 10));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.metrics.dropped_messages), 0));
  cr_assert(eq(sz, stats_counter_get(dd->super.worker.instance.queue->metrics.shared.memory_usage), 0));
  cr_assert(eq(i32, dd->super.shared_seq_num, 11), "%d", dd->super.shared_seq_num);
}

MainLoopOptions main_loop_options = {0};

static void
setup(void)
{
  app_startup();

  main_loop = main_loop_get_instance();
  main_loop_init(main_loop, &main_loop_options);
  cfg_set_current_version(main_loop_get_current_config(main_loop));

  main_loop_worker_allocate_thread_space(2);
  main_loop_worker_finalize_thread_space();
  _setup_dd();
}

static void
teardown(void)
{
  _teardown_dd();
  main_loop_deinit(main_loop);
  app_shutdown();
}

TestSuite(logthrdestdrv, .init = setup, .fini = teardown);

/* flags(destination-failover): two workers, the ones in
 * failover_down_workers never connect */

#define FAILOVER_NUM_WORKERS 2
#define FAILOVER_UP_WORKER 0
#define FAILOVER_DOWN_WORKER 1

static gint failover_down_workers;
static gint failover_connect_attempts[FAILOVER_NUM_WORKERS];
static gint failover_inserts[FAILOVER_NUM_WORKERS];
static TestThreadedDestDriver *fdd;

static gboolean
_failover_worker_connect(LogThreadedDestWorker *s)
{
  g_atomic_int_inc(&failover_connect_attempts[s->worker_index]);
  return !(failover_down_workers & (1 << s->worker_index));
}

static LogThreadedResult
_failover_worker_insert(LogThreadedDestWorker *s, LogMessage *msg)
{
  g_atomic_int_inc(&failover_inserts[s->worker_index]);
  return LTR_SUCCESS;
}

static LogThreadedDestWorker *
_failover_worker_construct(LogThreadedDestDriver *o, gint worker_index)
{
  LogThreadedDestWorker *self = g_new0(LogThreadedDestWorker, 1);

  log_threaded_dest_worker_init_instance(self, o, worker_index);
  self->connect = _failover_worker_connect;
  self->insert = _failover_worker_insert;
  return self;
}

static gboolean
_spin_until_count(gint *counter, gint expected)
{
  gint c = 0;

  while (g_atomic_int_get(counter) < expected && c < MAX_SPIN_ITERATIONS)
    {
      _sleep_msec(1);
      c++;
    }
  return g_atomic_int_get(counter) >= expected;
}

static void
_wait_for_connect_attempts(gint worker_index, gint expected_attempts)
{
  cr_assert(_spin_until_count(&failover_connect_attempts[worker_index], expected_attempts),
            "worker %d did not attempt to connect %d times", worker_index, expected_attempts);
}

static void
_setup_failover_dd(gint down_workers, const gchar *partition_key)
{
  GlobalConfig *cfg = main_loop_get_current_config(main_loop);

  failover_down_workers = down_workers;
  memset(failover_connect_attempts, 0, sizeof(failover_connect_attempts));
  memset(failover_inserts, 0, sizeof(failover_inserts));

  fdd = test_threaded_dd_new(cfg);
  fdd->super.worker.construct = _failover_worker_construct;
  fdd->super.time_reopen = 1;
  log_threaded_dest_driver_set_num_workers(&fdd->super.super.super, FAILOVER_NUM_WORKERS);
  if (partition_key)
    {
      LogTemplate *template = log_template_new(cfg, NULL);
      cr_assert(log_template_compile(template, partition_key, NULL));
      log_threaded_dest_driver_set_worker_partition_key_ref(&fdd->super.super.super, template);
    }

  cr_assert(log_pipe_pre_config_init(&fdd->super.super.super.super));
  cr_assert(log_pipe_init(&fdd->super.super.super.super));
  cr_assert(log_pipe_post_config_init(&fdd->super.super.super.super));

  /* a worker marks itself unreachable right after its failed connect
   * attempt, the second attempt proves the first one was accounted for */
  for (gint i = 0; i < FAILOVER_NUM_WORKERS; i++)
    _wait_for_connect_attempts(i, (down_workers & (1 << i)) ? 2 : 1);
}

/* returns whether the destination accepted the message */
static gboolean
_queue_message(const gchar *pid, gboolean destination_failover)
{
  LogPathDelivery delivery = LOG_PATH_DELIVERY_PENDING;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  LogMessage *msg = create_sample_message();

  log_msg_set_value(msg, LM_V_PID, pid, -1);
  path_options.delivery = destination_failover ? &delivery : NULL;
  log_pipe_queue(&fdd->super.super.super.super, msg, &path_options);
  return delivery != LOG_PATH_DELIVERY_REJECTED;
}

/* a $PID value that the "$PID" partition key maps to @worker_index */
static const gchar *
_pid_for_worker(gint worker_index)
{
  static gchar pid[16];

  for (gint i = 0; ; i++)
    {
      g_snprintf(pid, sizeof(pid), "%d", i);
      if (g_str_hash(pid) % FAILOVER_NUM_WORKERS == worker_index)
        return pid;
    }
}

static gint
_queued_on_worker(gint worker_index)
{
  return log_queue_get_length(fdd->super.workers[worker_index]->queue);
}

Test(logthrdestdrv_failover, round_robin_skips_unreachable_workers)
{
  _setup_failover_dd(1 << FAILOVER_DOWN_WORKER, NULL);

  for (gint i = 0; i < 10; i++)
    cr_assert(_queue_message("1", TRUE));

  _spin_for_counter_value(fdd->super.metrics.written_messages, 10);
  cr_assert(eq(int, g_atomic_int_get(&failover_inserts[FAILOVER_UP_WORKER]), 10));
  cr_assert(eq(int, _queued_on_worker(FAILOVER_DOWN_WORKER), 0));
}

Test(logthrdestdrv_failover, round_robin_rejects_when_no_worker_is_reachable)
{
  _setup_failover_dd((1 << FAILOVER_UP_WORKER) | (1 << FAILOVER_DOWN_WORKER), NULL);

  cr_assert(not(_queue_message("1", TRUE)));
  cr_assert(eq(int, _queued_on_worker(FAILOVER_UP_WORKER), 0));
  cr_assert(eq(int, _queued_on_worker(FAILOVER_DOWN_WORKER), 0));
}

Test(logthrdestdrv_failover, partitioned_message_of_an_unreachable_worker_is_rejected)
{
  _setup_failover_dd(1 << FAILOVER_DOWN_WORKER, "$PID");

  cr_assert(not(_queue_message(_pid_for_worker(FAILOVER_DOWN_WORKER), TRUE)));
  cr_assert(eq(int, _queued_on_worker(FAILOVER_DOWN_WORKER), 0));

  cr_assert(_queue_message(_pid_for_worker(FAILOVER_UP_WORKER), TRUE));
  _spin_for_counter_value(fdd->super.metrics.written_messages, 1);
  cr_assert(eq(int, g_atomic_int_get(&failover_inserts[FAILOVER_UP_WORKER]), 1));
}

Test(logthrdestdrv_failover, unreachable_worker_still_buffers_without_destination_failover)
{
  _setup_failover_dd(1 << FAILOVER_DOWN_WORKER, "$PID");

  cr_assert(_queue_message(_pid_for_worker(FAILOVER_DOWN_WORKER), FALSE));
  cr_assert(eq(int, _queued_on_worker(FAILOVER_DOWN_WORKER), 1));
}

/* a paced worker: the test picks its insert result, and insert attempt N
 * blocks until the test allows N attempts, so the test can act while a
 * retry is in flight; its connect(), when it has one, always succeeds */

static gint paced_insert_result;
static gint paced_insert_allowance;
static gboolean paced_worker_has_connect;

static LogThreadedResult
_paced_worker_insert(LogThreadedDestWorker *s, LogMessage *msg)
{
  gint attempt = g_atomic_int_add(&failover_inserts[s->worker_index], 1) + 1;

  _spin_until_count(&paced_insert_allowance, attempt);
  return g_atomic_int_get(&paced_insert_result);
}

static LogThreadedDestWorker *
_paced_worker_construct(LogThreadedDestDriver *o, gint worker_index)
{
  LogThreadedDestWorker *self = g_new0(LogThreadedDestWorker, 1);

  log_threaded_dest_worker_init_instance(self, o, worker_index);
  if (paced_worker_has_connect)
    self->connect = _failover_worker_connect;
  self->insert = _paced_worker_insert;
  return self;
}

static void
_setup_paced_dd(LogThreadedResult insert_result, gint insert_allowance, gboolean with_connect)
{
  GlobalConfig *cfg = main_loop_get_current_config(main_loop);

  failover_down_workers = 0;
  memset(failover_inserts, 0, sizeof(failover_inserts));
  g_atomic_int_set(&paced_insert_result, insert_result);
  g_atomic_int_set(&paced_insert_allowance, insert_allowance);
  paced_worker_has_connect = with_connect;

  fdd = test_threaded_dd_new(cfg);
  fdd->super.worker.construct = _paced_worker_construct;
  /* the suspend timer fires at once, the blocking insert paces the retries */
  fdd->super.time_reopen = 0;

  cr_assert(log_pipe_pre_config_init(&fdd->super.super.super.super));
  cr_assert(log_pipe_init(&fdd->super.super.super.super));
  cr_assert(log_pipe_post_config_init(&fdd->super.super.super.super));
}

static void
_wait_for_inserts(gint worker_index, gint expected_attempts)
{
  cr_assert(_spin_until_count(&failover_inserts[worker_index], expected_attempts),
            "worker %d did not attempt %d inserts", worker_index, expected_attempts);
}

static void
_wait_for_reachable(gint worker_index)
{
  gint *unreachable = &fdd->super.workers[worker_index]->unreachable;
  gint c = 0;

  while (g_atomic_int_get(unreachable) && c < MAX_SPIN_ITERATIONS)
    {
      _sleep_msec(1);
      c++;
    }
  gboolean still_unreachable = g_atomic_int_get(unreachable);
  cr_assert(not(still_unreachable), "worker %d did not become reachable", worker_index);
}

static void
_assert_rewound_batch_is_the_probe(gboolean with_connect)
{
  _setup_paced_dd(LTR_NOT_CONNECTED, 1, with_connect);

  /* nothing has failed yet */
  cr_assert(_queue_message("1", TRUE));

  /* the retry of the failed message is in flight: it is the only probe, so
   * nothing new is accepted for failover, but the path without it buffers */
  _wait_for_inserts(0, 2);
  cr_assert(not(_queue_message("1", TRUE)));
  cr_assert(eq(int, _queued_on_worker(0), 0));
  cr_assert(_queue_message("1", FALSE));
  cr_assert(eq(int, _queued_on_worker(0), 1));

  /* a failed retry proves nothing */
  g_atomic_int_set(&paced_insert_allowance, 2);
  _wait_for_inserts(0, 3);
  cr_assert(not(_queue_message("1", TRUE)));

  /* a delivered one does */
  g_atomic_int_set(&paced_insert_result, LTR_SUCCESS);
  g_atomic_int_set(&paced_insert_allowance, G_MAXINT);
  _spin_for_counter_value(fdd->super.metrics.written_messages, 2);
  cr_assert(_queue_message("1", TRUE));
  _spin_for_counter_value(fdd->super.metrics.written_messages, 3);
  cr_assert(eq(sz, stats_counter_get(fdd->super.super.rejected_messages), 2));
}

Test(logthrdestdrv_failover, worker_stays_unreachable_until_its_rewound_batch_is_delivered)
{
  _assert_rewound_batch_is_the_probe(FALSE);
}

Test(logthrdestdrv_failover, successful_connect_alone_does_not_make_a_worker_reachable)
{
  _assert_rewound_batch_is_the_probe(TRUE);
}

Test(logthrdestdrv_failover, worker_is_reachable_again_after_dropping_its_batch)
{
  _setup_paced_dd(LTR_DROP, G_MAXINT, FALSE);

  cr_assert(_queue_message("1", TRUE));
  _spin_for_counter_value(fdd->super.metrics.dropped_messages, 1);

  /* nothing left to retry: new messages are the only probe */
  _wait_for_reachable(0);
  g_atomic_int_set(&paced_insert_result, LTR_SUCCESS);
  cr_assert(_queue_message("1", TRUE));
  _spin_for_counter_value(fdd->super.metrics.written_messages, 1);
}

Test(logthrdestdrv_failover, worker_is_reachable_again_after_exhausting_its_retries)
{
  _setup_paced_dd(LTR_ERROR, 1, FALSE);
  fdd->super.retries_on_error_max = 2;

  cr_assert(_queue_message("1", TRUE));
  _wait_for_inserts(0, 2);
  cr_assert(not(_queue_message("1", TRUE)));

  /* the last retry drops the batch without suspending */
  g_atomic_int_set(&paced_insert_allowance, G_MAXINT);
  _spin_for_counter_value(fdd->super.metrics.dropped_messages, 1);
  _wait_for_reachable(0);
  g_atomic_int_set(&paced_insert_result, LTR_SUCCESS);
  cr_assert(_queue_message("1", TRUE));
  _spin_for_counter_value(fdd->super.metrics.written_messages, 1);
}

static void
failover_setup(void)
{
  app_startup();

  main_loop = main_loop_get_instance();
  main_loop_init(main_loop, &main_loop_options);
  cfg_set_current_version(main_loop_get_current_config(main_loop));

  main_loop_worker_allocate_thread_space(FAILOVER_NUM_WORKERS);
  main_loop_worker_finalize_thread_space();
}

static void
failover_teardown(void)
{
  /* a blocked paced insert must not stall the worker's shutdown */
  g_atomic_int_set(&paced_insert_allowance, G_MAXINT);
  main_loop_sync_worker_startup_and_teardown();
  log_pipe_deinit(&fdd->super.super.super.super);
  log_pipe_unref(&fdd->super.super.super.super);
  main_loop_deinit(main_loop);
  app_shutdown();
}

TestSuite(logthrdestdrv_failover, .init = failover_setup, .fini = failover_teardown);

/* flush-on-key-change: a single worker that records the size of its batches */

#define KEY_CHANGE_MAX_FLUSHES 8

static TestThreadedDestDriver *kdd;
static gint key_change_messages_queued;
static gint key_change_flush_sizes[KEY_CHANGE_MAX_FLUSHES];
static gint key_change_flushes;

static LogThreadedResult
_key_change_insert(LogThreadedDestDriver *s, LogMessage *msg)
{
  /* hold the first message until the rest is queued too, so that all of
   * them are processed in one go and a batch only ends where we expect */
  _spin_until_count(&key_change_messages_queued, 1);
  return LTR_QUEUED;
}

static LogThreadedResult
_key_change_flush(LogThreadedDestDriver *s)
{
  gint batch_size = s->worker.instance.batch_size;

  /* flush is invoked without a batch too */
  if (batch_size == 0)
    return LTR_SUCCESS;

  gint flushes = g_atomic_int_get(&key_change_flushes);
  if (flushes < KEY_CHANGE_MAX_FLUSHES)
    key_change_flush_sizes[flushes] = batch_size;
  g_atomic_int_set(&key_change_flushes, flushes + 1);
  return LTR_SUCCESS;
}

static void
_setup_key_change_dd(gboolean flush_on_key_change)
{
  GlobalConfig *cfg = main_loop_get_current_config(main_loop);

  kdd = test_threaded_dd_new(cfg);
  kdd->super.worker.insert = _key_change_insert;
  kdd->super.worker.flush = _key_change_flush;
  kdd->super.batch_lines = 100;

  LogTemplate *template = log_template_new(cfg, NULL);
  cr_assert(log_template_compile(template, "$PID", NULL));
  log_threaded_dest_driver_set_worker_partition_key_ref(&kdd->super.super.super, template);
  log_threaded_dest_driver_set_flush_on_worker_key_change(&kdd->super.super.super, flush_on_key_change);

  cr_assert(log_pipe_pre_config_init(&kdd->super.super.super.super));
  cr_assert(log_pipe_init(&kdd->super.super.super.super));
  cr_assert(log_pipe_post_config_init(&kdd->super.super.super.super));
}

static void
_queue_keyed_messages_and_wait_for_processing(const gchar **keys, gint num_keys)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;

  for (gint i = 0; i < num_keys; i++)
    {
      LogMessage *msg = create_sample_message();

      log_msg_set_value(msg, LM_V_PID, keys[i], -1);
      log_pipe_queue(&kdd->super.super.super.super, msg, &path_options);
    }
  g_atomic_int_set(&key_change_messages_queued, 1);
  _spin_for_counter_value(kdd->super.metrics.written_messages, num_keys);
}

static void
_assert_flush_sizes(const gint *expected, gint num_expected)
{
  cr_assert(eq(int, g_atomic_int_get(&key_change_flushes), num_expected));
  for (gint i = 0; i < num_expected; i++)
    cr_assert(eq(int, key_change_flush_sizes[i], expected[i]), "unexpected size of batch #%d", i);
}

Test(logthrdestdrv_key_change, batch_is_flushed_when_the_partition_key_changes)
{
  _setup_key_change_dd(TRUE);

  const gchar *keys[] = { "a", "a", "a", "b", "b", "c" };
  _queue_keyed_messages_and_wait_for_processing(keys, G_N_ELEMENTS(keys));

  const gint expected[] = { 3, 2, 1 };
  _assert_flush_sizes(expected, G_N_ELEMENTS(expected));
}

Test(logthrdestdrv_key_change, batch_is_kept_together_without_flush_on_key_change)
{
  _setup_key_change_dd(FALSE);

  const gchar *keys[] = { "a", "a", "a", "b", "b", "c" };
  _queue_keyed_messages_and_wait_for_processing(keys, G_N_ELEMENTS(keys));

  const gint expected[] = { 6 };
  _assert_flush_sizes(expected, G_N_ELEMENTS(expected));
}

static void
key_change_setup(void)
{
  app_startup();

  main_loop = main_loop_get_instance();
  main_loop_init(main_loop, &main_loop_options);
  cfg_set_current_version(main_loop_get_current_config(main_loop));

  main_loop_worker_allocate_thread_space(2);
  main_loop_worker_finalize_thread_space();

  g_atomic_int_set(&key_change_messages_queued, 0);
  g_atomic_int_set(&key_change_flushes, 0);
  memset(key_change_flush_sizes, 0, sizeof(key_change_flush_sizes));
}

static void
key_change_teardown(void)
{
  /* a held insert must not stall the worker's shutdown */
  g_atomic_int_set(&key_change_messages_queued, 1);
  main_loop_sync_worker_startup_and_teardown();
  log_pipe_deinit(&kdd->super.super.super.super);
  log_pipe_unref(&kdd->super.super.super.super);
  main_loop_deinit(main_loop);
  app_shutdown();
}

TestSuite(logthrdestdrv_key_change, .init = key_change_setup, .fini = key_change_teardown);
