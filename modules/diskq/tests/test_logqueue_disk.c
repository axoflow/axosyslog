/*
 * Copyright (c) 2023 Attila Szakacs
 * Copyright (c) 2025 László Várady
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
#include "libtest/queue_utils_lib.h"
#include "libtest/grab-logging.h"
#include "libtest/parameterized.h"
#include "test_diskq_tools.h"

#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "apphook.h"
#include "hostname.h"

#include "logqueue-disk.h"
#include "logqueue-disk-reliable.h"
#include "logqueue-disk-non-reliable.h"

static void
_assert_file_exists(const gchar *filename)
{
  struct stat st;
  cr_assert(ne(int, stat(filename, &st), -1), "File does not exist: %s", filename);
}

static void
_push_corrupted_msg(LogQueue *queue)
{
  feed_some_messages(queue, 1);

  gint fd = open(log_queue_disk_get_filename(queue), O_RDWR, 0600);
  cr_assert(gt(int, fd, -1), "Failed to open disk queue file: %s", log_queue_disk_get_filename(queue));
  cr_assert(eq(int, ftruncate(fd, QDISK_RESERVED_SPACE), 0),
            "Failed to make disk queue file corrupted: %s", log_queue_disk_get_filename(queue));
  close(fd);
}

static void
_pop_msg(LogQueue *queue)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *msg = log_queue_pop_head(queue, &path_options);

  // If the message was stored in front_cache in addition to qdisk, it can be popped successfully.
  if (msg)
    log_msg_unref(msg);
}

static void
_assert_log_queue_disk_reliable_is_empty(LogQueue *q)
{
  LogQueueDiskReliable *queue = (LogQueueDiskReliable *) q;

  cr_assert(eq(uint, g_queue_get_length(queue->front_cache), 0));
  cr_assert(eq(uint, g_queue_get_length(queue->flow_control_window), 0));
  cr_assert(eq(uint, g_queue_get_length(queue->backlog), 0));
  cr_assert(eq(i64, qdisk_get_length(queue->super.qdisk), 0));

  cr_assert(not(zero(ptr, q->metrics.shared.memory_usage)));
  cr_assert(not(zero(ptr, q->metrics.shared.queued_messages)));

  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.memory_usage), 0));
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(q->metrics.owned.memory_usage), 0));
  cr_assert(eq(sz, stats_counter_get(q->metrics.owned.queued_messages), 0));
}

Test(logqueue_disk, restart_corrupted_reliable)
{
  start_grabbing_messages();

  const gchar *filename = "restart_corrupted_reliable.rqf";
  const gchar *corrupted_filename = "restart_corrupted_reliable.rqf.corrupted";
  const gchar *corrupted2_filename = "restart_corrupted_reliable.rqf.corrupted-2";
  const gchar *corrupted3_filename = "restart_corrupted_reliable.rqf.corrupted-3";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, TRUE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_flow_control_window_bytes_set(&options, 4096);
  disk_queue_options_front_cache_size_set(&options, 2);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_reliable_new(&options, filename, "restart_corrupted_reliable", STATS_LEVEL0,
                                                driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);

  cr_assert(log_queue_disk_start(queue));
  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(filename);
  _assert_log_queue_disk_reliable_is_empty(queue);

  _push_corrupted_msg(queue);
  _push_corrupted_msg(queue);
  _pop_msg(queue);

  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(corrupted_filename);
  _assert_file_exists(filename);
  _assert_log_queue_disk_reliable_is_empty(queue);

  _push_corrupted_msg(queue);
  _push_corrupted_msg(queue);
  _pop_msg(queue);

  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(corrupted_filename);
  _assert_file_exists(corrupted2_filename);
  _assert_file_exists(filename);
  _assert_log_queue_disk_reliable_is_empty(queue);

  _push_corrupted_msg(queue);
  _push_corrupted_msg(queue);
  _pop_msg(queue);

  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(corrupted_filename);
  _assert_file_exists(corrupted2_filename);
  _assert_file_exists(corrupted3_filename);
  _assert_file_exists(filename);
  _assert_log_queue_disk_reliable_is_empty(queue);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  unlink(corrupted_filename);
  unlink(corrupted2_filename);
  unlink(corrupted3_filename);

  stop_grabbing_messages();
}

/* the length of the record is kept, but its content cannot be deserialized */
static void
_damage_first_msg(LogQueue *queue)
{
  const gchar damage[8] = { 0 };

  gint fd = open(log_queue_disk_get_filename(queue), O_RDWR, 0600);
  cr_assert(gt(int, fd, -1));
  cr_assert(eq(i64, pwrite(fd, damage, sizeof(damage), QDISK_RESERVED_SPACE + sizeof(guint32)), sizeof(damage)));
  close(fd);
}

static LogQueue *
_create_queue_with_front_cache(DiskQueueOptions *options, gboolean reliable, const gchar *filename,
                               gint front_cache_size)
{
  memset(options, 0, sizeof(*options));
  disk_queue_options_set_default_options(options);
  disk_queue_options_reliable_set(options, reliable);
  disk_queue_options_capacity_bytes_set(options, MIN_CAPACITY_BYTES);
  disk_queue_options_flow_control_window_bytes_set(options, 4096);
  disk_queue_options_front_cache_size_set(options, front_cache_size);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = reliable
                    ? log_queue_disk_reliable_new(options, filename, filename, STATS_LEVEL0, driver_sck_builder,
                                                  queue_sck_builder)
                    : log_queue_disk_non_reliable_new(options, filename, filename, STATS_LEVEL0, driver_sck_builder,
                                                      queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);
  return queue;
}

static LogQueue *
_create_queue(DiskQueueOptions *options, gboolean reliable, const gchar *filename)
{
  return _create_queue_with_front_cache(options, reliable, filename, 0);
}

static void
_destroy_queue(LogQueue *queue, DiskQueueOptions *options)
{
  gchar *filename = g_strdup(log_queue_disk_get_filename(queue));
  gboolean persistent;

  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(options);
  unlink(filename);
  g_free(filename);
}

static void
_assert_counters(LogQueue *queue, gsize queued, gsize dropped)
{
  cr_assert(eq(sz, stats_counter_get(queue->metrics.shared.queued_messages), queued));
  cr_assert(eq(sz, stats_counter_get(queue->metrics.owned.queued_messages), queued));
  cr_assert(eq(sz, stats_counter_get(queue->metrics.shared.dropped_messages), dropped));
}

static void
_assert_damaged_counter(LogQueue *queue, gsize damaged)
{
  cr_assert(eq(sz, stats_counter_get(((LogQueueDisk *) queue)->metrics.damaged_events), damaged));
}

typedef struct _DamagedMessageParams
{
  gboolean reliable;
  gboolean peek;
} DamagedMessageParams;

static DamagedMessageParams damaged_message_params[] =
{
  { .reliable = TRUE, .peek = FALSE },
  { .reliable = TRUE, .peek = TRUE },
  { .reliable = FALSE, .peek = FALSE },
  { .reliable = FALSE, .peek = TRUE },
};

static void
_assert_placeholder(LogMessage *msg, const gchar *filename)
{
  cr_assert(not(zero(ptr, msg)));
  gchar *expected = g_strdup_printf("filename='%s', offset='%d'", filename, QDISK_RESERVED_SPACE);
  const gchar *text = log_msg_get_value(msg, LM_V_MESSAGE, NULL);
  cr_assert(strstr(text, "damaged") && strstr(text, expected), "unexpected message: %s", text);
  cr_assert(eq(str, (gchar *) log_msg_get_value(msg, LM_V_PROGRAM, NULL), "syslog-ng"));
  cr_assert(eq(str, (gchar *) log_msg_get_value(msg, LM_V_HOST, NULL), (gchar *) get_local_hostname_short()));
  g_free(expected);
  log_msg_unref(msg);
}

StaticParameterizedTest(DamagedMessageParams *params, damaged_message_params, logqueue_disk,
                        placeholder_is_returned_for_a_message_that_cannot_be_deserialized, .timeout = 10)
{
  gchar *filename = g_strdup_printf("damaged_message_%d_%d.qf", params->reliable, params->peek);
  DiskQueueOptions options;
  LogQueue *queue = _create_queue(&options, params->reliable, filename);

  cr_assert(log_queue_disk_start(queue));
  feed_some_messages(queue, 2);
  _damage_first_msg(queue);

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  if (params->peek)
    {
      _assert_placeholder(log_queue_peek_head(queue), filename);
      _assert_counters(queue, 2, 0);
      _assert_damaged_counter(queue, 0);
    }
  _assert_placeholder(log_queue_pop_head(queue, &path_options), filename);
  _assert_counters(queue, 1, 0);

  LogMessage *msg = log_queue_pop_head(queue, &path_options);
  cr_assert(not(zero(ptr, msg)));
  cr_assert(eq(int, msg->flags & LF_INTERNAL, 0));
  log_msg_unref(msg);
  cr_assert(zero(ptr, log_queue_pop_head(queue, &path_options)));

  _assert_counters(queue, 0, 0);
  _assert_damaged_counter(queue, 1);

  _destroy_queue(queue, &options);
  g_free(filename);
}

static gboolean reliable_params[] = { TRUE, FALSE };

StaticParameterizedTest(gboolean *reliable, reliable_params, logqueue_disk,
                        messages_of_a_corrupted_queue_are_counted_as_dropped)
{
  gchar *filename = g_strdup_printf("corrupted_queue_%d.qf", *reliable);
  gchar *corrupted_filename = g_strdup_printf("%s.corrupted", filename);
  DiskQueueOptions options;
  LogQueue *queue = _create_queue(&options, *reliable, filename);

  cr_assert(log_queue_disk_start(queue));
  feed_some_messages(queue, 3);
  _assert_counters(queue, 3, 0);
  cr_assert(eq(int, truncate(filename, QDISK_RESERVED_SPACE), 0));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  cr_assert(zero(ptr, log_queue_pop_head(queue, &path_options)));
  _assert_file_exists(corrupted_filename);
  _assert_counters(queue, 0, 3);

  _destroy_queue(queue, &options);
  unlink(corrupted_filename);
  g_free(corrupted_filename);
  g_free(filename);
}

/* the first message is in the memory, the file is found to be corrupted while popping it */
Test(logqueue_disk, only_the_lost_message_is_counted_as_dropped_when_filling_the_front_cache)
{
  const gchar *filename = "front_cache.qf";
  DiskQueueOptions options;
  LogQueue *queue = _create_queue_with_front_cache(&options, FALSE, filename, 1);

  cr_assert(log_queue_disk_start(queue));
  feed_some_messages(queue, 2);
  _assert_counters(queue, 2, 0);
  cr_assert(eq(int, truncate(filename, QDISK_RESERVED_SPACE), 0));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *msg = log_queue_pop_head(queue, &path_options);
  cr_assert(not(zero(ptr, msg)));
  log_msg_unref(msg);
  _assert_file_exists("front_cache.qf.corrupted");
  _assert_counters(queue, 0, 1);
  cr_assert(zero(ptr, log_queue_pop_head(queue, &path_options)));

  _destroy_queue(queue, &options);
  unlink("front_cache.qf.corrupted");
}

static void
_assert_log_queue_disk_non_reliable_is_empty(LogQueue *q)
{
  LogQueueDiskNonReliable *queue = (LogQueueDiskNonReliable *) q;

  cr_assert(eq(int, queue->front_cache.len, 0));
  cr_assert(eq(int, queue->front_cache_output.len, 0));
  cr_assert(eq(int, queue->flow_control_window.len, 0));
  cr_assert(eq(int, queue->backlog.len, 0));
  cr_assert(eq(i64, qdisk_get_length(queue->super.qdisk), 0));

  cr_assert(not(zero(ptr, q->metrics.shared.memory_usage)));
  cr_assert(not(zero(ptr, q->metrics.shared.queued_messages)));

  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.memory_usage), 0));
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(q->metrics.owned.memory_usage), 0));
  cr_assert(eq(sz, stats_counter_get(q->metrics.owned.queued_messages), 0));
}

Test(logqueue_disk, restart_corrupted_non_reliable)
{
  start_grabbing_messages();

  const gchar *filename = "restart_corrupted_non_reliable.qf";
  const gchar *corrupted_filename = "restart_corrupted_non_reliable.qf.corrupted";
  const gchar *corrupted2_filename = "restart_corrupted_non_reliable.qf.corrupted-2";
  const gchar *corrupted3_filename = "restart_corrupted_non_reliable.qf.corrupted-3";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_flow_control_window_bytes_set(&options, 4096);
  disk_queue_options_front_cache_size_set(&options, 0);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_non_reliable_new(&options, filename, "restart_corrupted_non_reliable", STATS_LEVEL0,
                                                    driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);

  cr_assert(log_queue_disk_start(queue));
  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(filename);
  _assert_log_queue_disk_non_reliable_is_empty(queue);

  _push_corrupted_msg(queue);
  _push_corrupted_msg(queue);
  _pop_msg(queue);

  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(corrupted_filename);
  _assert_file_exists(filename);
  _assert_log_queue_disk_non_reliable_is_empty(queue);

  _push_corrupted_msg(queue);
  _push_corrupted_msg(queue);
  _pop_msg(queue);

  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(corrupted_filename);
  _assert_file_exists(corrupted2_filename);
  _assert_file_exists(filename);
  _assert_log_queue_disk_non_reliable_is_empty(queue);

  _push_corrupted_msg(queue);
  _push_corrupted_msg(queue);
  _pop_msg(queue);

  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(corrupted_filename);
  _assert_file_exists(corrupted2_filename);
  _assert_file_exists(corrupted3_filename);
  _assert_file_exists(filename);
  _assert_log_queue_disk_non_reliable_is_empty(queue);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  unlink(corrupted_filename);
  unlink(corrupted2_filename);
  unlink(corrupted3_filename);

  stop_grabbing_messages();
}

static void
_assert_log_queue_disk_non_reliable_has_messages_in_front_cache(LogQueue *q, LogQueueDiskMemoryQueue *expected_queue,
    guint num_of_messages)
{
  LogQueueDiskNonReliable *queue = (LogQueueDiskNonReliable *) q;

  LogMessage *msg = log_msg_new_empty();
  const gssize log_msg_size = log_msg_get_size(msg);
  log_msg_unref(msg);

  cr_assert(not(zero(ptr, expected_queue)));
  cr_assert(eq(i64, expected_queue->len, num_of_messages));
  cr_assert(eq(int, queue->flow_control_window.len, 0));
  cr_assert(eq(int, queue->backlog.len, 0));
  cr_assert(eq(i64, qdisk_get_length(queue->super.qdisk), 0));

  cr_assert(not(zero(ptr, q->metrics.shared.memory_usage)));
  cr_assert(not(zero(ptr, q->metrics.shared.queued_messages)));

  cr_assert(eq(i64, stats_counter_get(q->metrics.shared.memory_usage), num_of_messages * log_msg_size));
  cr_assert(eq(sz, stats_counter_get(q->metrics.shared.queued_messages), num_of_messages));
  cr_assert(eq(i64, stats_counter_get(q->metrics.owned.memory_usage), num_of_messages * log_msg_size));
  cr_assert(eq(sz, stats_counter_get(q->metrics.owned.queued_messages), num_of_messages));
}

Test(logqueue_disk, restart_corrupted_non_reliable_with_front_cache)
{
  start_grabbing_messages();

  const gchar *filename = "restart_corrupted_non_reliable_with_front_cache.qf";
  const gchar *corrupted_filename = "restart_corrupted_non_reliable_with_front_cache.qf.corrupted";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_flow_control_window_bytes_set(&options, 4096);
  disk_queue_options_front_cache_size_set(&options, 1);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_non_reliable_new(&options, filename, "restart_corrupted_non_reliable_with_front_cache",
                                                    STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  LogQueueDiskNonReliable *queue_disk_non_reliable = (LogQueueDiskNonReliable *) queue;

  cr_assert(log_queue_disk_start(queue));
  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(filename);
  _assert_log_queue_disk_non_reliable_is_empty(queue);

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  LogMessage *msg = log_msg_new_empty();
  log_queue_push_tail(queue, msg, &path_options);

  _assert_log_queue_disk_non_reliable_has_messages_in_front_cache(queue, &queue_disk_non_reliable->front_cache, 1);

  log_queue_disk_restart_corrupted(&queue_disk_non_reliable->super);

  cr_assert(eq(str, log_queue_disk_get_filename(queue), filename));
  _assert_file_exists(corrupted_filename);
  _assert_file_exists(filename);

  _assert_log_queue_disk_non_reliable_has_messages_in_front_cache(queue, &queue_disk_non_reliable->front_cache, 1);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  stats_cluster_key_builder_free(queue_sck_builder);
  queue_sck_builder = stats_cluster_key_builder_new();
  queue = log_queue_disk_non_reliable_new(&options, filename, "restart_corrupted_non_reliable_with_front_cache",
                                          STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  queue_disk_non_reliable = (LogQueueDiskNonReliable *) queue;

  cr_assert(log_queue_disk_start(queue));

  // front_cache.limit = 1 so this causes front_cache_output.limit = 0 on constructor, this way the message will loaded into front_cache
  _assert_log_queue_disk_non_reliable_has_messages_in_front_cache(queue, &queue_disk_non_reliable->front_cache, 1);

  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  unlink(corrupted_filename);

  stop_grabbing_messages();
}

Test(logqueue_disk, restart_corrupted_with_multiple_queues)
{
  start_grabbing_messages();

  const gchar *filename_1 = "restart_corrupted_with_multiple_queues_1.rqf";
  const gchar *filename_1_corrupted = "restart_corrupted_with_multiple_queues_1.rqf.corrupted";
  const gchar *filename_2 = "restart_corrupted_with_multiple_queues_2.rqf";
  const gchar *filename_2_corrupted = "restart_corrupted_with_multiple_queues_2.rqf.corrupted";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, TRUE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_flow_control_window_bytes_set(&options, 4096);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue_1 = log_queue_disk_reliable_new(&options, filename_1, "restart_corrupted_with_multiple_queues_1",
                                                  STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);
  queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue_2 = log_queue_disk_reliable_new(&options, filename_2, "restart_corrupted_with_multiple_queues_2",
                                                  STATS_LEVEL0, driver_sck_builder, queue_sck_builder);

  cr_assert(log_queue_disk_start(queue_1));
  cr_assert(log_queue_disk_start(queue_2));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  log_queue_push_tail(queue_1, log_msg_new_empty(), &path_options);
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 0));

  log_queue_push_tail(queue_2, log_msg_new_empty(), &path_options);
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 2));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 2));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 1));

  gboolean persistent;
  log_queue_disk_stop(queue_1, &persistent);
  log_queue_unref(queue_1);

  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 1));

  stats_cluster_key_builder_free(queue_sck_builder);
  queue_sck_builder = stats_cluster_key_builder_new();
  queue_1 = log_queue_disk_reliable_new(&options, filename_1, "restart_corrupted_with_multiple_queues_1",
                                        STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  cr_assert(log_queue_disk_start(queue_1));

  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 2));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 2));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 1));

  log_queue_disk_restart_corrupted((LogQueueDisk *) queue_1);

  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 1));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 1));

  log_queue_disk_restart_corrupted((LogQueueDisk *) queue_2);
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_1->metrics.owned.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.shared.queued_messages), 0));
  cr_assert(eq(sz, stats_counter_get(queue_2->metrics.owned.queued_messages), 0));

  stats_cluster_key_builder_free(driver_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);
  log_queue_disk_stop(queue_1, &persistent);
  log_queue_disk_stop(queue_2, &persistent);
  log_queue_unref(queue_1);
  log_queue_unref(queue_2);
  disk_queue_options_destroy(&options);
  unlink(filename_1);
  unlink(filename_1_corrupted);
  unlink(filename_2);
  unlink(filename_2_corrupted);

  stop_grabbing_messages();
}

static inline void
_pop_msgs(LogQueue *queue, gint num_of_messages)
{
  for (gint i = 1; i <= num_of_messages + 1; i++)
    _pop_msg(queue);
}

Test(logqueue_disk, test_non_reliable_queue_front_cache_size)
{
  gint front_cache_size = 1024;
  start_grabbing_messages();

  const gchar *filename = "test_nrq_front_cache_size.qf";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_front_cache_size_set(&options, front_cache_size);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_non_reliable_new(&options, filename, "test_nrq_front_cache_size",
                                                    STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  LogQueueDiskNonReliable *nrq = (LogQueueDiskNonReliable *) queue;
  stats_cluster_key_builder_free(queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);

  cr_assert(log_queue_disk_start(queue));
  _assert_log_queue_disk_non_reliable_is_empty(queue);
  cr_assert(eq(int, nrq->front_cache.limit, front_cache_size/2));
  cr_assert(eq(int, nrq->front_cache_output.limit, front_cache_size/2));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.flow_control_requested = TRUE;

  for (gint i = 1; i <= front_cache_size/2; i++)
    {
      log_queue_push_tail(queue, log_msg_new_empty(), &path_options);
      cr_assert(eq(int, nrq->front_cache.len, i));
    }

  _pop_msg(queue);

  for (gint i = 1; i <= front_cache_size/2; i++)
    log_queue_push_tail(queue, log_msg_new_empty(), &path_options);

  cr_assert(eq(i64, log_queue_get_length(queue), front_cache_size - 1));
  cr_assert(eq(int, nrq->front_cache.len, front_cache_size/2));
  cr_assert(eq(int, nrq->front_cache_output.len, front_cache_size/2 - 1));

  log_queue_push_tail(queue, log_msg_new_empty(), &path_options);
  log_queue_push_tail(queue, log_msg_new_empty(), &path_options);
  cr_assert(eq(i64, qdisk_get_length(nrq->super.qdisk), 2));

  _pop_msgs(queue, front_cache_size + 1);
  log_queue_ack_backlog(queue, front_cache_size + 2);

  _assert_log_queue_disk_non_reliable_is_empty(queue);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  stop_grabbing_messages();
}

Test(logqueue_disk, test_non_reliable_queue_segments)
{
  gint front_cache_size = 4096;
  gint additional_messages = 9999;
  start_grabbing_messages();

  const gchar *filename = "test_nrq_segments.qf";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_capacity_bytes_set(&options, 100*1024*1024);
  disk_queue_options_front_cache_size_set(&options, front_cache_size);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_non_reliable_new(&options, filename, "test_nrq_segments",
                                                    STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  LogQueueDiskNonReliable *nrq = (LogQueueDiskNonReliable *) queue;
  stats_cluster_key_builder_free(queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);

  cr_assert(log_queue_disk_start(queue));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.flow_control_requested = TRUE;

  for (gint i = 1; i <= front_cache_size/2; i++)
    log_queue_push_tail(queue, log_msg_new_empty(), &path_options);

  _assert_log_queue_disk_non_reliable_has_messages_in_front_cache(queue, &nrq->front_cache, front_cache_size/2);

  for (gint i = 1; i <= additional_messages; i++)
    log_queue_push_tail(queue, log_msg_new_empty(), &path_options);

  cr_assert(eq(int, nrq->front_cache.len, front_cache_size/2));
  cr_assert(eq(i64, qdisk_get_length(nrq->super.qdisk), additional_messages));

  _pop_msg(queue);
  cr_assert(eq(int, nrq->front_cache_output.len, front_cache_size/2));
  cr_assert(eq(int, nrq->front_cache.len, front_cache_size/2));
  cr_assert(eq(i64, qdisk_get_length(nrq->super.qdisk), additional_messages - front_cache_size/2 - 1));
  cr_assert(eq(i64, log_queue_get_length(queue), front_cache_size/2 + additional_messages - 1));

  _pop_msgs(queue, front_cache_size/2 + additional_messages - 1);
  cr_assert(eq(int, nrq->backlog.len, front_cache_size/2 + additional_messages));
  log_queue_ack_backlog(queue, front_cache_size/2 + additional_messages);

  _assert_log_queue_disk_non_reliable_is_empty(queue);

  LogMessage *msg1 = log_msg_new_empty();
  LogMessage *msg2 = log_msg_new_empty();
  log_queue_push_tail(queue, log_msg_ref(msg1), &path_options);
  log_queue_push_tail(queue, log_msg_ref(msg2), &path_options);
  for (gint i = 1; i <= additional_messages; i++)
    log_queue_push_tail(queue, log_msg_new_empty(), &path_options);

  cr_assert(eq(int, nrq->front_cache_output.len, 0));
  LogMessage *peeked_msg = log_queue_peek_head(queue);
  cr_assert(eq(ptr, peeked_msg, msg1));
  log_msg_unref(msg1);
  log_msg_unref(peeked_msg);

  _pop_msg(queue);
  cr_assert(ne(int, nrq->front_cache_output.len, 0));

  peeked_msg = log_queue_peek_head(queue);
  cr_assert(eq(ptr, peeked_msg, msg2));
  log_msg_unref(msg2);
  log_msg_unref(peeked_msg);

  _pop_msgs(queue, additional_messages + 1);
  log_queue_ack_backlog(queue, additional_messages + 2);

  _assert_log_queue_disk_non_reliable_is_empty(queue);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  stop_grabbing_messages();
}

Test(logqueue_disk, test_non_reliable_queue_rewind)
{
  gint front_cache_size = 1024;
  start_grabbing_messages();

  const gchar *filename = "test_nrq_rewind.qf";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_front_cache_size_set(&options, front_cache_size);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_non_reliable_new(&options, filename, "test_nrq_rewind",
                                                    STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  LogQueueDiskNonReliable *nrq = (LogQueueDiskNonReliable *) queue;
  stats_cluster_key_builder_free(queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);

  cr_assert(log_queue_disk_start(queue));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.flow_control_requested = TRUE;

  for (gint i = 1; i <= 5555; i++)
    log_queue_push_tail(queue, log_msg_new_empty(), &path_options);

  _pop_msgs(queue, 5555);
  cr_assert(eq(int, nrq->front_cache_output.len, 0));
  log_queue_rewind_backlog(queue, 3);
  cr_assert(eq(int, nrq->front_cache_output.len, 3));
  log_queue_rewind_backlog_all(queue);
  cr_assert(eq(int, nrq->front_cache_output.len, 5555));

  _pop_msgs(queue, 5555);
  log_queue_ack_backlog(queue, 5555);

  _assert_log_queue_disk_non_reliable_is_empty(queue);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  stop_grabbing_messages();
}

Test(logqueue_disk, test_non_reliable_queue_rewind_keeps_queue_node)
{
  start_grabbing_messages();

  const gchar *filename = "test_nrq_rewind_keeps_queue_node.qf";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_front_cache_size_set(&options, 2);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_non_reliable_new(&options, filename, "test_nrq_rewind_keeps_queue_node",
                                                    STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  stats_cluster_key_builder_free(queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);

  cr_assert(log_queue_disk_start(queue));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.flow_control_requested = TRUE;

  LogMessage *msg = log_msg_new_empty();
  log_queue_push_tail(queue, log_msg_ref(msg), &path_options);

  _pop_msg(queue);
  gint cur_node = msg->cur_node;

  for (gint i = 0; i < 300; i++)
    {
      log_queue_rewind_backlog(queue, 1);
      _pop_msg(queue);
    }

  cr_assert(eq(int, msg->cur_node, cur_node), "Retrying the message allocated queue nodes: %d -> %d",
            cur_node, msg->cur_node);

  log_queue_ack_backlog(queue, 1);
  log_msg_unref(msg);

  _assert_log_queue_disk_non_reliable_is_empty(queue);

  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  stop_grabbing_messages();
}

Test(logqueue_disk, test_non_reliable_queue_persistance)
{
  gint front_cache_size = 1024;
  start_grabbing_messages();

  const gchar *filename = "test_nrq_persist.qf";

  DiskQueueOptions options = {0};
  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_front_cache_size_set(&options, front_cache_size);

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  LogQueue *queue = log_queue_disk_non_reliable_new(&options, filename, "test_nrq_persist",
                                                    STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  LogQueueDiskNonReliable *nrq = (LogQueueDiskNonReliable *) queue;

  cr_assert(log_queue_disk_start(queue));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.flow_control_requested = TRUE;

  for (gint i = 1; i <= 5555; i++)
    log_queue_push_tail(queue, log_msg_new_empty(), &path_options);

  _pop_msg(queue);
  log_queue_ack_backlog(queue, 1);
  cr_assert(eq(int, nrq->front_cache_output.len, front_cache_size/2));
  cr_assert(eq(int, nrq->front_cache.len, front_cache_size/2));
  cr_assert(eq(i64, qdisk_get_length(nrq->super.qdisk), 5555 - front_cache_size - 1));

  /* restart */
  gboolean persistent;
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);

  queue = log_queue_disk_non_reliable_new(&options, filename, "test_nrq_persist",
                                          STATS_LEVEL0, driver_sck_builder, queue_sck_builder);
  nrq = (LogQueueDiskNonReliable *) queue;

  cr_assert(log_queue_disk_start(queue));

  // the loaded front_cache elements are now distributed between front_cache and front_cache_output
  cr_assert(eq(int, nrq->front_cache_output.len, front_cache_size/2));
  cr_assert(eq(int, nrq->front_cache.len, front_cache_size/2));
  cr_assert(eq(i64, qdisk_get_length(nrq->super.qdisk), 5555 - front_cache_size - 1));

  log_queue_push_tail(queue, log_msg_new_empty(), &path_options);
  cr_assert(eq(i64, log_queue_get_length(queue), 5555));
  _pop_msgs(queue, 5555);
  log_queue_ack_backlog(queue, 5555);

  log_queue_push_tail(queue, log_msg_new_empty(), &path_options);
  log_queue_push_tail(queue, log_msg_new_empty(), &path_options);
  cr_assert(eq(int, nrq->front_cache.len, 2));
  _pop_msg(queue);
  log_queue_ack_backlog(queue, 1);

  cr_assert(eq(int, nrq->front_cache_output.len, 1));
  _pop_msg(queue);
  log_queue_ack_backlog(queue, 1);

  _assert_log_queue_disk_non_reliable_is_empty(queue);

  stats_cluster_key_builder_free(queue_sck_builder);
  stats_cluster_key_builder_free(driver_sck_builder);
  log_queue_disk_stop(queue, &persistent);
  log_queue_unref(queue);
  disk_queue_options_destroy(&options);
  unlink(filename);
  stop_grabbing_messages();
}

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
  configuration->stats_options.level = STATS_LEVEL1;
  cfg_init(configuration);
}

static void
teardown(void)
{
  cfg_free(configuration);
  app_shutdown();
}

TestSuite(logqueue_disk, .init = setup, .fini = teardown);
