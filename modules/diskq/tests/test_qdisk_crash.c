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

/*
 * Recovers the queue from the state its file is in at each crash point of
 * qdisk.c, and expects to find all records that were pushed successfully.
 *
 * If only syslog-ng crashes, everything written so far is kept by the kernel,
 * so a copy of the file is what we would find after the restart.
 *
 * At a power loss only the parts synced with fsync(yes) are guaranteed to be on
 * the disk.  Anything written since then may or may not be there, so we try
 * every combination of
 *
 *   - the header last synced or the current one, and
 *   - the records last synced or the current ones.
 *
 * The recovery may be interrupted too, so it is repeated from each state the
 * header is in meanwhile.
 */

#include <criterion/criterion.h>
#include <criterion/new/assert.h>

#include "libtest/parameterized.h"

#include "syslog-ng.h"
#include "apphook.h"
#include "qdisk.h"
#include "scratch-buffers.h"

#include <unistd.h>

Test(qdisk_crash, fsync_is_turned_off_for_non_reliable_queues)
{
  DiskQueueOptions options = {0};

  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, TRUE);
  disk_queue_options_set_fsync(&options, TRUE);
  disk_queue_options_check_plugin_settings(&options);
  cr_assert(options.use_fsync);

  disk_queue_options_reliable_set(&options, FALSE);
  disk_queue_options_check_plugin_settings(&options);
  cr_assert(not(options.use_fsync));

  disk_queue_options_destroy(&options);
}

/* the crash points are only compiled in with --enable-debug */
#if SYSLOG_NG_ENABLE_DEBUG

typedef struct _CrashParams
{
  gboolean use_fsync;
  gdouble truncate_size_ratio;
  gboolean prealloc;
  gboolean same_size;
} CrashParams;

static gchar *queue_filename;
static gchar *crashed_filename;

static gboolean same_size;
static gboolean crash_at_points;
static const gchar *failing_point;
static GHashTable *reached_points;

static GString *synced_header;
static GString *synced_records;

/* sequence numbers: [first_unacked, next_seq) must survive, the first in_backlog of them are popped */
static guint32 first_unacked;
static guint32 next_seq;
static guint32 in_backlog;

static gboolean
_serialize_record(SerializeArchive *sa, gpointer user_data)
{
  guint32 seq = *(guint32 *) user_data;

  /* old records do not line up with the new ones if the sizes are different */
  gsize len = same_size ? 50000 : 20000 + (seq * 7919) % 90000;
  gchar *payload = g_malloc(len);
  memset(payload, 'a' + seq % 26, len);

  gboolean success = serialize_write_uint32(sa, seq) && serialize_archive_write_bytes(sa, payload, len);
  g_free(payload);
  return success;
}

static GString *
_format_record(guint32 seq)
{
  GString *record = g_string_new(NULL);
  GError *error = NULL;

  cr_assert(qdisk_serialize(record, _serialize_record, &seq, &error));
  return record;
}

static gboolean
_push(QDisk *qdisk, guint32 seq)
{
  GString *record = _format_record(seq);
  gboolean success = qdisk_push_tail(qdisk, record);

  g_string_free(record, TRUE);
  return success;
}

static guint32
_check_record(const GString *popped, const gchar *context)
{
  cr_assert(ge(sz, popped->len, sizeof(guint32)));

  guint32 seq;
  memcpy(&seq, popped->str, sizeof(seq));
  seq = GUINT32_FROM_BE(seq);

  GString *expected = _format_record(seq);
  cr_assert(popped->len == expected->len - sizeof(guint32) &&
            memcmp(popped->str, expected->str + sizeof(guint32), popped->len) == 0,
            "Damaged record, %s", context);

  g_string_free(expected, TRUE);
  return seq;
}

static guint32
_pop(QDisk *qdisk, const gchar *context)
{
  GString *popped = g_string_new(NULL);
  cr_assert(qdisk_pop_head(qdisk, popped), "Cannot read a record, %s", context);

  guint32 seq = _check_record(popped, context);
  g_string_free(popped, TRUE);
  return seq;
}

static guint32
_peek_and_remove(QDisk *qdisk, const gchar *context)
{
  GString *peeked = g_string_new(NULL);
  cr_assert(qdisk_peek_head(qdisk, peeked), "Cannot read a record, %s", context);
  cr_assert(qdisk_remove_head(qdisk), "Cannot remove a record, %s", context);

  guint32 seq = _check_record(peeked, context);
  g_string_free(peeked, TRUE);
  return seq;
}

static DiskQueueOptions *
_options_new(const CrashParams *params)
{
  DiskQueueOptions *options = g_new0(DiskQueueOptions, 1);
  disk_queue_options_set_default_options(options);
  disk_queue_options_capacity_bytes_set(options, MIN_CAPACITY_BYTES);
  disk_queue_options_reliable_set(options, TRUE);
  disk_queue_options_set_truncate_size_ratio(options, params->truncate_size_ratio);
  disk_queue_options_set_prealloc(options, params->prealloc);
  disk_queue_options_set_fsync(options, params->use_fsync);
  return options;
}

static void
_options_free(DiskQueueOptions *options)
{
  disk_queue_options_destroy(options);
  g_free(options);
}

static void
_assign(GString *target, const gchar *data, gsize len)
{
  g_string_truncate(target, 0);
  g_string_append_len(target, data, len);
}

static void
_read_queue_file(GString *header, GString *records)
{
  gchar *content;
  gsize len;

  cr_assert(g_file_get_contents(queue_filename, &content, &len, NULL));
  cr_assert(ge(sz, len, QDISK_RESERVED_SPACE));

  if (header)
    _assign(header, content, QDISK_RESERVED_SPACE);
  if (records)
    _assign(records, content + QDISK_RESERVED_SPACE, len - QDISK_RESERVED_SPACE);
  g_free(content);
}

static gboolean
_save_header_during_recovery(QDisk *qdisk, const gchar *point, gpointer user_data)
{
  GHashTable *headers = (GHashTable *) user_data;
  GString *header = g_string_new(NULL);
  g_string_set_size(header, QDISK_RESERVED_SPACE);

  FILE *f = fopen(crashed_filename, "rb");
  cr_assert(f);
  cr_assert(eq(sz, fread(header->str, 1, header->len, f), header->len));
  cr_assert(eq(int, fclose(f), 0));

  g_hash_table_add(reached_points, (gpointer) point);
  g_hash_table_insert(headers, header, (gpointer) point);
  return TRUE;
}

static void
_recover_and_check(const GString *header, const GString *records, const gchar *context, GHashTable *recovery_headers)
{
  FILE *f = fopen(crashed_filename, "wb");
  cr_assert(f);
  cr_assert(eq(sz, fwrite(header->str, 1, header->len, f), header->len));
  cr_assert(eq(sz, fwrite(records->str, 1, records->len, f), records->len));
  cr_assert(eq(int, fclose(f), 0));

  const CrashParams params = { .truncate_size_ratio = 1 };
  DiskQueueOptions *options = _options_new(&params);
  QDisk *qdisk = qdisk_new(options, "TEST", crashed_filename);
  if (recovery_headers)
    qdisk_set_debug_hook(qdisk, _save_header_during_recovery, recovery_headers);
  cr_assert(qdisk_start(qdisk, NULL, NULL), "Cannot load the queue, %s", context);
  qdisk_set_debug_hook(qdisk, NULL, NULL);
  cr_assert(qdisk_rewind_backlog(qdisk, qdisk_get_backlog_count(qdisk)));

  /* damage may only turn up later, so the records pushed after the restart must survive too */
  gboolean pushed_after_restart = _push(qdisk, G_MAXUINT32);

  gint64 length = qdisk_get_length(qdisk) - (pushed_after_restart ? 1 : 0);
  guint32 first = first_unacked;
  for (gint64 i = 0; i < length; i++)
    {
      guint32 seq = _pop(qdisk, context);
      if (i == 0)
        first = seq;
      cr_assert(seq == first + i, "Unexpected record, %s", context);
      cr_assert(qdisk_ack_backlog(qdisk));
    }

  /* already acked records may be repeated, and the one being pushed may be there */
  cr_assert(first <= first_unacked, "Lost the first records, %s", context);
  cr_assert(first + length >= next_seq, "Lost the last records, %s", context);
  cr_assert(first + length <= next_seq + 1, "Too many records, %s", context);

  if (pushed_after_restart)
    cr_assert(_pop(qdisk, context) == G_MAXUINT32, "Lost the record pushed after the restart, %s", context);
  cr_assert(qdisk_get_next_head_position(qdisk) == qdisk_get_writer_head(qdisk),
            "The length does not match the records, %s", context);

  /* only close the file, its records would not be checked at the next start after a clean stop */
  qdisk_unload_hdr(qdisk);
  qdisk_free(qdisk);
  _options_free(options);
  unlink(crashed_filename);
}

static void
_free_string(gpointer string)
{
  g_string_free((GString *) string, TRUE);
}

static void
_assert_recovery(const GString *header, const GString *records, const gchar *point, const gchar *state)
{
  gchar *context = g_strdup_printf("crashed at: %s, file: %s", point, state);
  GHashTable *recovery_headers = g_hash_table_new_full((GHashFunc) g_string_hash, (GEqualFunc) g_string_equal,
                                                       _free_string, NULL);

  _recover_and_check(header, records, context, recovery_headers);

  GHashTableIter iter;
  gpointer recovery_header, recovery_point;
  g_hash_table_iter_init(&iter, recovery_headers);
  while (g_hash_table_iter_next(&iter, &recovery_header, &recovery_point))
    {
      if (g_string_equal((const GString *) recovery_header, header))
        continue;

      gchar *recovery_context = g_strdup_printf("%s, crashed again at: %s", context, (const gchar *) recovery_point);
      _recover_and_check((const GString *) recovery_header, records, recovery_context, NULL);
      g_free(recovery_context);
    }

  g_hash_table_unref(recovery_headers);
  g_free(context);
}

static void
_assert_queue_survives_crash(QDisk *qdisk, const gchar *point)
{
  GString *header = g_string_new(NULL);
  GString *records = g_string_new(NULL);
  _read_queue_file(header, records);

  _assert_recovery(header, records, point, "current header, current records");

  if (qdisk_get_options(qdisk)->use_fsync)
    {
      gboolean header_differs = !g_string_equal(header, synced_header);
      gboolean records_differ = !g_string_equal(records, synced_records);

      if (header_differs)
        _assert_recovery(synced_header, records, point, "synced header, current records");
      if (records_differ)
        _assert_recovery(header, synced_records, point, "current header, synced records");
      if (header_differs && records_differ)
        _assert_recovery(synced_header, synced_records, point, "synced header, synced records");
    }

  g_string_free(header, TRUE);
  g_string_free(records, TRUE);
}

static gboolean
_debug_hook(QDisk *qdisk, const gchar *point, gpointer user_data)
{
  g_hash_table_add(reached_points, (gpointer) point);

  /* do not rely on this syncing the header, which is only modified through a mapping */
  if (strcmp(point, "records-synced") == 0)
    _read_queue_file(NULL, synced_records);
  else if (strcmp(point, "header-synced") == 0)
    _read_queue_file(synced_header, NULL);

  if (crash_at_points)
    _assert_queue_survives_crash(qdisk, point);

  return g_strcmp0(point, failing_point) != 0;
}

static QDisk *
_start_queue(DiskQueueOptions *options)
{
  QDisk *qdisk = qdisk_new(options, "TEST", queue_filename);

  qdisk_set_debug_hook(qdisk, _debug_hook, NULL);
  cr_assert(qdisk_start(qdisk, NULL, NULL));
  crash_at_points = TRUE;
  return qdisk;
}

static void
_stop_queue(QDisk *qdisk)
{
  crash_at_points = FALSE;
  cr_assert(qdisk_stop(qdisk, NULL, NULL));
  qdisk_free(qdisk);
}

static gboolean
_push_next(QDisk *qdisk)
{
  if (!_push(qdisk, next_seq))
    return FALSE;

  next_seq++;
  return TRUE;
}

static void
_pop_next(QDisk *qdisk)
{
  guint32 expected_seq = first_unacked + in_backlog;

  /* cover both ways of consuming a record */
  guint32 seq = expected_seq % 2 ? _peek_and_remove(qdisk, "no crash") : _pop(qdisk, "no crash");
  cr_assert(eq(u32, seq, expected_seq));
  in_backlog++;
}

static void
_ack_next(QDisk *qdisk)
{
  in_backlog--;
  first_unacked++;
  cr_assert(qdisk_ack_backlog(qdisk));
  qdisk_reset_file_if_empty(qdisk);
}

static void
_rewind(QDisk *qdisk)
{
  cr_assert(qdisk_rewind_backlog(qdisk, in_backlog));
  in_backlog = 0;
}

static void
_assert_reached(const gchar *point)
{
  cr_assert(g_hash_table_contains(reached_points, point), "The test does not cover this point: %s", point);
}

static CrashParams crash_params[] =
{
  { .use_fsync = FALSE, .truncate_size_ratio = 1 },
  { .use_fsync = FALSE, .truncate_size_ratio = 0 },
  { .use_fsync = TRUE, .truncate_size_ratio = 1 },
  { .use_fsync = TRUE, .truncate_size_ratio = 0 },
  { .use_fsync = TRUE, .truncate_size_ratio = 0.1 },
  { .use_fsync = TRUE, .truncate_size_ratio = 1, .prealloc = TRUE },
  { .use_fsync = FALSE, .truncate_size_ratio = 1, .same_size = TRUE },
  { .use_fsync = TRUE, .truncate_size_ratio = 1, .same_size = TRUE },
};

StaticParameterizedTest(CrashParams *params, crash_params, qdisk_crash, pushed_records_survive)
{
  same_size = params->same_size;
  DiskQueueOptions *options = _options_new(params);
  QDisk *qdisk = _start_queue(options);

  /* mostly pushes for a while, then mostly pops, so the queue gets full, wraps and gets empty */
  GRand *rnd = g_rand_new_with_seed(1423);
  gboolean was_full = FALSE;
  for (gint i = 0; i < 400; i++)
    {
      gint push_percent = i % 100 < 40 ? 70 : 5;
      gint action = g_rand_int_range(rnd, 0, 100);

      if (g_rand_int_range(rnd, 0, 100) < push_percent)
        was_full |= !_push_next(qdisk);
      else if (action < 5)
        _rewind(qdisk);
      else if (action < 50 && in_backlog > 0)
        _ack_next(qdisk);
      else if (qdisk_get_length(qdisk) > 0)
        _pop_next(qdisk);
    }
  g_rand_free(rnd);

  cr_assert(was_full);
  _assert_reached("record-written");
  _assert_reached("record-pushed");
  _assert_reached("write-head-wrapped-after-push");
  _assert_reached("record-popped");
  _assert_reached("record-acked");
  _assert_reached("backlog-rewound");
  _assert_reached("empty-file-reset");
  _assert_reached("push-header-partial");
  _assert_reached("pop-header-partial");
  _assert_reached("remove-header-partial");
  _assert_reached("backlog-header-partial");
  _assert_reached("ack-header-partial");
  _assert_reached("rewind-header-partial-1");
  _assert_reached("rewind-header-partial-2");
  _assert_reached("reset-header-partial-1");
  _assert_reached("reset-header-partial-2");
  _assert_reached("recovered-header-partial-1");
  _assert_reached("recovered-header-partial-2");
  _assert_reached("recovered-header-partial-3");
  _assert_reached("recovered-header-partial-4");
  _assert_reached("recovered-empty-header-partial-1");
  _assert_reached("recovered-empty-header-partial-2");
  _assert_reached("recovered-empty-header-partial-3");
  _assert_reached("recovered-empty-header-partial-4");
  if (params->use_fsync)
    {
      _assert_reached("records-synced");
      _assert_reached("header-synced");
    }
  if (params->truncate_size_ratio < 1)
    _assert_reached("file-truncated");
  if (!params->same_size)
    _assert_reached("write-head-wrapped-before-push");

  _stop_queue(qdisk);
  _options_free(options);
}

Test(qdisk_crash, records_are_synced_when_fsync_is_turned_on)
{
  const CrashParams params = { .use_fsync = FALSE, .truncate_size_ratio = 1 };
  const CrashParams fsync_params = { .use_fsync = TRUE, .truncate_size_ratio = 1 };
  DiskQueueOptions *options = _options_new(&params);
  DiskQueueOptions *fsync_options = _options_new(&fsync_params);
  QDisk *qdisk = _start_queue(options);

  _read_queue_file(synced_header, synced_records);
  for (gint i = 0; i < 3; i++)
    cr_assert(_push_next(qdisk));

  /* the records were not synced so far, a power loss in the middle of this may damage the queue */
  crash_at_points = FALSE;
  qdisk_set_options(qdisk, fsync_options);
  crash_at_points = TRUE;

  _assert_queue_survives_crash(qdisk, "fsync turned on");

  _stop_queue(qdisk);
  _options_free(options);
  _options_free(fsync_options);
}

Test(qdisk_crash, records_are_not_synced_again_if_fsync_was_already_on)
{
  const CrashParams params = { .use_fsync = TRUE, .truncate_size_ratio = 1 };
  DiskQueueOptions *options = _options_new(&params);
  DiskQueueOptions *new_options = _options_new(&params);
  QDisk *qdisk = _start_queue(options);

  cr_assert(_push_next(qdisk));
  _assert_reached("records-synced");
  _assert_reached("header-synced");

  g_hash_table_remove_all(reached_points);
  qdisk_set_options(qdisk, new_options);
  cr_assert(eq(int, g_hash_table_size(reached_points), 0), "The file was synced again");

  _stop_queue(qdisk);
  _options_free(options);
  _options_free(new_options);
}

static const gchar *push_fail_points[] = { "write-record", "sync-records", "sync-header" };

StaticParameterizedTest(const gchar **fail_point, push_fail_points, qdisk_crash, failed_push_is_not_accepted)
{
  const CrashParams params = { .use_fsync = TRUE, .truncate_size_ratio = 1 };
  DiskQueueOptions *options = _options_new(&params);
  QDisk *qdisk = _start_queue(options);

  cr_assert(_push_next(qdisk));

  failing_point = *fail_point;
  cr_assert(not(_push_next(qdisk)));
  cr_assert(eq(i64, qdisk_get_length(qdisk), 1));
  failing_point = NULL;

  cr_assert(_push_next(qdisk));
  cr_assert(eq(i64, qdisk_get_length(qdisk), 2));
  for (gint i = 0; i < 2; i++)
    {
      _pop_next(qdisk);
      _ack_next(qdisk);
    }

  _stop_queue(qdisk);
  _options_free(options);
}

static void
_setup_crash_tests(void)
{
  /* the tests run in parallel, in separate processes */
  queue_filename = g_strdup_printf("test_qdisk_crash_%d.rqf", (gint) getpid());
  crashed_filename = g_strdup_printf("test_qdisk_crash_%d_crashed.rqf", (gint) getpid());
  synced_header = g_string_new(NULL);
  synced_records = g_string_new(NULL);
  reached_points = g_hash_table_new(g_str_hash, g_str_equal);
}

static void
_teardown_crash_tests(void)
{
  unlink(queue_filename);
  g_free(queue_filename);
  g_free(crashed_filename);
  g_string_free(synced_header, TRUE);
  g_string_free(synced_records, TRUE);
  g_hash_table_unref(reached_points);
}

#else

static void
_setup_crash_tests(void)
{
}

static void
_teardown_crash_tests(void)
{
}

#endif

static void
setup(void)
{
  app_startup();
  _setup_crash_tests();
}

static void
teardown(void)
{
  _teardown_crash_tests();
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(qdisk_crash, .init = setup, .fini = teardown);
