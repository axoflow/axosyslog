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
 * Kills a process at every crash and fail point of qdisk.c, in various states
 * of the queue, and checks that the queue file left behind can be used.
 *
 * This is not a unit test: it is built with everything else, but it only runs
 * if asked for, and in CI when the queue changes:
 *
 *   make check-qdisk-crash-files
 *
 * It needs --enable-debug, as the points are not compiled in without that.
 * Files that cannot be used are saved to the directory given in the command
 * line, --keep saves the good ones too.
 *
 * For each state and operation:
 *
 *   - run the operation once to list the points it passes,
 *   - for each point: build the same state in a new process, and kill it there,
 *   - for each fail point: make it fail, and kill the process at each point
 *     after that, and once when the operation is finished.
 *
 * The points are collected from the source of qdisk.c.  It is an error if two
 * of them have the same name, or if one is never reached.  Add a new state or
 * operation in the latter case.
 *
 * Only the death of the process is covered here, see test_qdisk_crash for
 * simulated power losses.
 */

#include "syslog-ng.h"
#include "apphook.h"
#include "logmsg/logmsg.h"
#include "logmsg/logmsg-serialize.h"
#include "qdisk.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#if SYSLOG_NG_ENABLE_DEBUG

#define QDISK_SOURCE TOP_SRCDIR "/modules/diskq/qdisk.c"

#define MAX_HITS 64
#define NEVER (-1)
#define AFTER_THE_OPERATION (-2)
#define FIRST_NEW_SEQ 1000000
#define CHILD_TIMEOUT_SEC 60

typedef struct _Config
{
  const gchar *name;
  gboolean use_fsync;
  gboolean truncate;
} Config;

static const Config configs[] =
{
  { "nosync", FALSE, FALSE },
  { "nosync-truncate", FALSE, TRUE },
  { "fsync", TRUE, FALSE },
  { "fsync-truncate", TRUE, TRUE },
};

typedef enum
{
  OP_PUSH,
  OP_POP,
  OP_REMOVE,
  OP_ACK,
  OP_REWIND,
  OP_STOP,
  OP_START,
  OP_RECOVER,
  OP_MAX
} Operation;

typedef struct _State
{
  const gchar *name;
  void (*build)(void);
} State;

typedef struct _Point
{
  gboolean can_fail;
  gint files;
} Point;

/* what a child process leaves for its parent, even if it is killed */
typedef struct _Report
{
  gchar error[256];
  gint hits;
  gchar hit[MAX_HITS][64];

  /* before the operation */
  gboolean possible;
  guint32 first_unacked;
  guint32 next_seq;
  guint32 in_backlog;

  gboolean finished;
  gboolean result;
} Report;

typedef struct _CrashedFile
{
  const State *state;
  Operation op;
  const gchar *point;      /* NULL: killed after the operation */
  const Report *report;
} CrashedFile;

static const Config *config;
static GHashTable *points;
static Report *report;
static gboolean in_child;

/* set for the operation we are going to be killed in */
static gboolean armed;
static gint crash_at;
static gint fail_at;

/* sequence numbers: [first_unacked, next_seq) are in the queue, the first in_backlog of these are popped */
static QDisk *qdisk;
static DiskQueueOptions options;
static guint32 first_unacked;
static guint32 next_seq;
static guint32 in_backlog;

static void _die(const gchar *format, ...) G_GNUC_PRINTF(1, 2) G_GNUC_NORETURN;

static void
_die(const gchar *format, ...)
{
  va_list args;

  va_start(args, format);
  if (in_child)
    g_vsnprintf(report->error, sizeof(report->error), format, args);
  else
    vfprintf(stderr, format, args);
  va_end(args);

  if (in_child)
    _exit(1);

  fputc('\n', stderr);
  exit(1);
}

#define NEED(condition) \
  do \
    { \
      if (!(condition)) \
        _die("%s:%d: not true: %s", __FILE__, __LINE__, #condition); \
    } \
  while (0)

/* messages */

static gchar *
_format_text(guint32 seq)
{
  /* the sizes differ, so that old records do not line up with the new ones */
  gsize len = 30000 + (seq * 7919) % 50000;
  gchar *text = g_malloc(len + 1);
  gint prefix_len = g_snprintf(text, len, "%u ", seq);

  for (gsize i = prefix_len; i < len; i++)
    text[i] = 'a' + (seq + i / 512) % 26;
  text[len] = 0;
  return text;
}

static gboolean
_serialize_message(SerializeArchive *sa, gpointer user_data)
{
  return log_msg_serialize((LogMessage *) user_data, sa, 0);
}

static gboolean
_deserialize_message(SerializeArchive *sa, gpointer user_data)
{
  LogMessage **msg = (LogMessage **) user_data;

  *msg = log_msg_deserialize(sa);
  return *msg != NULL;
}

static GString *
_format_record(guint32 seq)
{
  LogMessage *msg = log_msg_new_empty();
  gchar *text = _format_text(seq);
  log_msg_set_value(msg, LM_V_MESSAGE, text, -1);
  g_free(text);

  GString *record = g_string_new(NULL);
  GError *error = NULL;
  NEED(qdisk_serialize(record, _serialize_message, msg, &error));
  log_msg_unref(msg);
  return record;
}

static gint64
_get_record_len(guint32 seq)
{
  GString *record = _format_record(seq);
  gint64 len = record->len;

  g_string_free(record, TRUE);
  return len;
}

/* returns the sequence number, or -1 if the content is not what was pushed */
static gint64
_parse_record(GString *record)
{
  LogMessage *msg = NULL;
  GError *error = NULL;

  if (!qdisk_deserialize(record, _deserialize_message, &msg, &error))
    {
      g_clear_error(&error);
      return -1;
    }

  const gchar *text = log_msg_get_value(msg, LM_V_MESSAGE, NULL);
  gint64 seq = g_ascii_strtoll(text, NULL, 10);
  gchar *expected = _format_text(seq);
  if (strcmp(text, expected) != 0)
    seq = -1;

  g_free(expected);
  log_msg_unref(msg);
  return seq;
}

/* operations */

static gboolean
_debug_hook(QDisk *self, const gchar *point, gpointer user_data)
{
  if (!armed)
    return TRUE;

  NEED(report->hits < MAX_HITS);
  gint hit = report->hits++;
  g_strlcpy(report->hit[hit], point, sizeof(report->hit[hit]));

  if (hit == crash_at)
    kill(getpid(), SIGKILL);
  return hit != fail_at;
}

static gboolean
_open_queue(const gchar *filename)
{
  qdisk = qdisk_new(&options, "SLRQ", filename);
  qdisk_set_debug_hook(qdisk, _debug_hook, NULL);
  return qdisk_start(qdisk, NULL, NULL);
}

/* the file is not marked as stopped cleanly, so the records are checked when it is opened again */
static void
_close_without_stop(void)
{
  qdisk_unload_hdr(qdisk);
  qdisk_free(qdisk);
}

static gboolean
_push_seq(guint32 seq)
{
  GString *record = _format_record(seq);
  gboolean success = qdisk_push_tail(qdisk, record);

  g_string_free(record, TRUE);
  return success;
}

static gboolean
_push(void)
{
  if (!_push_seq(next_seq))
    return FALSE;

  next_seq++;
  return TRUE;
}

static gboolean
_pop(void)
{
  GString *record = g_string_new(NULL);
  gboolean success = qdisk_pop_head(qdisk, record);

  if (success)
    {
      NEED(_parse_record(record) == first_unacked + in_backlog);
      in_backlog++;
    }
  g_string_free(record, TRUE);
  return success;
}

static gboolean
_remove(void)
{
  if (!qdisk_remove_head(qdisk))
    return FALSE;

  in_backlog++;
  return TRUE;
}

static gboolean
_ack(void)
{
  if (!qdisk_ack_backlog(qdisk))
    return FALSE;

  qdisk_reset_file_if_empty(qdisk);
  first_unacked++;
  in_backlog--;
  return TRUE;
}

static gboolean
_rewind(void)
{
  if (!qdisk_rewind_backlog(qdisk, in_backlog))
    return FALSE;

  in_backlog = 0;
  return TRUE;
}

static gboolean
_stop(void)
{
  return qdisk_stop(qdisk, NULL, NULL);
}

static const gchar *operation_names[OP_MAX] = { "push", "pop", "remove", "ack", "rewind", "stop", "start", "recover" };

static gboolean (*operations[OP_MAX])(void) = { _push, _pop, _remove, _ack, _rewind, _stop, NULL, NULL };

static gboolean
_is_operation_possible(Operation op)
{
  switch (op)
    {
    case OP_POP:
    case OP_REMOVE:
      return qdisk_get_length(qdisk) > 0;
    case OP_ACK:
    case OP_REWIND:
      return in_backlog > 0;
    default:
      return TRUE;
    }
}

/* states: each one checks that the heads are where its name says */

#define BACKLOG_HEAD qdisk_get_backlog_head(qdisk)
#define READ_HEAD qdisk_get_reader_head(qdisk)
#define WRITE_HEAD qdisk_get_writer_head(qdisk)
#define BEGINNING QDISK_RESERVED_SPACE
#define CAPACITY qdisk_get_maximum_size(qdisk)

static gint64
_get_end_of_next_push(void)
{
  return WRITE_HEAD + _get_record_len(next_seq);
}

static gint64
_get_end_of_next_pop(void)
{
  return READ_HEAD + _get_record_len(first_unacked + in_backlog);
}

static gint64
_get_end_of_next_ack(void)
{
  return BACKLOG_HEAD + _get_record_len(first_unacked);
}

static void
_repeat(gint times, gboolean (*operation)(void))
{
  for (gint i = 0; i < times; i++)
    NEED(operation());
}

static void
_build_empty(void)
{
  NEED(BACKLOG_HEAD == BEGINNING && READ_HEAD == BEGINNING && WRITE_HEAD == BEGINNING);
}

static void
_build_few(void)
{
  _repeat(5, _push);
  NEED(BACKLOG_HEAD == BEGINNING && READ_HEAD == BEGINNING);
  NEED(READ_HEAD < WRITE_HEAD && WRITE_HEAD < CAPACITY);
}

static void
_build_middle(void)
{
  _repeat(10, _push);
  _repeat(6, _pop);
  _repeat(3, _ack);
  NEED(BEGINNING < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD && READ_HEAD < WRITE_HEAD && WRITE_HEAD < CAPACITY);
}

static void
_build_before_wrap(void)
{
  _repeat(4, _push);
  _repeat(3, _pop);
  _repeat(2, _ack);
  while (_get_end_of_next_push() < CAPACITY)
    NEED(_push());
  NEED(BEGINNING < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD && READ_HEAD < WRITE_HEAD && WRITE_HEAD < CAPACITY);
}

static void
_build_crossed(void)
{
  _repeat(10, _push);
  _repeat(8, _pop);
  _repeat(5, _ack);
  while (WRITE_HEAD > BACKLOG_HEAD)
    NEED(_push());
  NEED(_push());
  NEED(BEGINNING < WRITE_HEAD && WRITE_HEAD < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD);
  NEED(_get_end_of_next_pop() < CAPACITY);
}

static void
_build_crossed_read_at_end(void)
{
  _build_crossed();
  while (_get_end_of_next_pop() < CAPACITY)
    NEED(_pop());
  NEED(BEGINNING < WRITE_HEAD && WRITE_HEAD < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD && READ_HEAD < CAPACITY);
}

static void
_build_read_wrapped(void)
{
  _build_crossed_read_at_end();
  _repeat(1, _push);
  _repeat(2, _pop);
  NEED(BEGINNING < READ_HEAD && READ_HEAD < WRITE_HEAD && WRITE_HEAD < BACKLOG_HEAD);
  NEED(_get_end_of_next_ack() < CAPACITY);
}

static void
_build_backlog_at_end(void)
{
  _build_read_wrapped();
  while (_get_end_of_next_ack() < CAPACITY)
    NEED(_ack());
  NEED(BEGINNING < READ_HEAD && READ_HEAD < WRITE_HEAD && WRITE_HEAD < BACKLOG_HEAD && BACKLOG_HEAD < CAPACITY);
}

static void
_build_second_lap(void)
{
  _build_backlog_at_end();
  _repeat(1, _ack);
  _repeat(3, _push);
  _repeat(2, _pop);
  _repeat(1, _ack);
  NEED(BEGINNING < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD && READ_HEAD < WRITE_HEAD && WRITE_HEAD < CAPACITY);
  /* there are old records after the write head */
  NEED(config->truncate || qdisk_get_file_size(qdisk) > CAPACITY);
}

static void
_build_full(void)
{
  _build_crossed();
  while (_push())
    ;
  NEED(BEGINNING < WRITE_HEAD && WRITE_HEAD < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD);
}

static void
_build_full_cannot_wrap(void)
{
  _repeat(8, _push);
  _repeat(4, _pop);
  while (_push())
    ;
  NEED(BACKLOG_HEAD == BEGINNING && BACKLOG_HEAD < READ_HEAD && READ_HEAD < WRITE_HEAD && WRITE_HEAD >= CAPACITY);
}

static void
_build_wrap_pending(void)
{
  _build_full_cannot_wrap();
  _repeat(2, _ack);
  NEED(BEGINNING < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD && READ_HEAD < WRITE_HEAD && WRITE_HEAD >= CAPACITY);
}

static void
_build_last(void)
{
  _repeat(5, _push);
  _repeat(5, _pop);
  _repeat(4, _ack);
  NEED(BEGINNING < BACKLOG_HEAD && BACKLOG_HEAD < READ_HEAD && READ_HEAD == WRITE_HEAD && in_backlog == 1);
}

static void
_build_last_at_end(void)
{
  _build_before_wrap();
  NEED(_push());
  while (qdisk_get_length(qdisk) > 0)
    NEED(_pop());
  while (in_backlog > 1)
    NEED(_ack());
  NEED(READ_HEAD == BEGINNING && WRITE_HEAD == BEGINNING && BEGINNING < BACKLOG_HEAD);
  NEED(_get_end_of_next_ack() >= CAPACITY);
}

static void
_build_single_unread(void)
{
  _repeat(4, _push);
  _repeat(3, _pop);
  _repeat(3, _ack);
  NEED(BEGINNING < BACKLOG_HEAD && BACKLOG_HEAD == READ_HEAD && READ_HEAD < WRITE_HEAD);
  /* the queue would look empty if this was removed from the length before it is added to the backlog */
  NEED(qdisk_get_length(qdisk) == 1 && in_backlog == 0);
}

static const State states[] =
{
  { "00-no-file", NULL },
  { "01-empty", _build_empty },
  { "02-few", _build_few },
  { "03-middle", _build_middle },
  { "04-before-wrap", _build_before_wrap },
  { "05-crossed", _build_crossed },
  { "06-crossed-read-at-end", _build_crossed_read_at_end },
  { "07-read-wrapped", _build_read_wrapped },
  { "08-backlog-at-end", _build_backlog_at_end },
  { "09-second-lap", _build_second_lap },
  { "10-full", _build_full },
  { "11-full-cannot-wrap", _build_full_cannot_wrap },
  { "12-wrap-pending", _build_wrap_pending },
  { "13-last", _build_last },
  { "14-last-at-end", _build_last_at_end },
  { "15-single-unread", _build_single_unread },
};

/* child processes */

static void
_enter_child(gboolean show_messages)
{
  in_child = TRUE;
  alarm(CHILD_TIMEOUT_SEC);

  if (show_messages)
    return;

  gint fd = open("/dev/null", O_WRONLY);
  NEED(fd >= 0 && dup2(fd, STDERR_FILENO) >= 0);
  close(fd);
}

static pid_t
_fork(void)
{
  memset(report, 0, sizeof(*report));
  fflush(NULL);

  pid_t pid = fork();
  NEED(pid >= 0);
  return pid;
}

static gint
_wait_for(pid_t pid)
{
  gint status;

  NEED(waitpid(pid, &status, 0) == pid);
  if (WIFSIGNALED(status) && WTERMSIG(status) != SIGKILL)
    g_snprintf(report->error, sizeof(report->error), "killed by signal %d", WTERMSIG(status));
  return status;
}

static void
_run_operation_in_child(const State *state, Operation op, const gchar *filename)
{
  if (state->build)
    {
      NEED(_open_queue(filename));
      state->build();
      NEED(qdisk_get_backlog_count(qdisk) == in_backlog);
      NEED(qdisk_get_length(qdisk) == next_seq - first_unacked - in_backlog);
      report->possible = _is_operation_possible(op);
    }
  else
    report->possible = op == OP_START;

  report->first_unacked = first_unacked;
  report->next_seq = next_seq;
  report->in_backlog = in_backlog;
  if (!report->possible)
    _exit(0);

  if (op == OP_START && state->build)
    NEED(_stop());
  else if (op == OP_RECOVER)
    _close_without_stop();

  armed = TRUE;
  report->result = operations[op] ? operations[op]() : _open_queue(filename);
  armed = FALSE;
  report->finished = TRUE;

  if (crash_at == AFTER_THE_OPERATION)
    kill(getpid(), SIGKILL);
  _exit(0);
}

/* crash and fail: index of the point among the ones passed by the operation */
static void
_run_operation(const State *state, Operation op, const gchar *filename, gint crash, gint fail)
{
  crash_at = crash;
  fail_at = fail;
  unlink(filename);

  pid_t pid = _fork();
  if (pid == 0)
    {
      _enter_child(FALSE);
      _run_operation_in_child(state, op, filename);
    }

  gint status = _wait_for(pid);
  gboolean as_expected = crash == NEVER ? WIFEXITED(status) && WEXITSTATUS(status) == 0
                         : WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
  if (!as_expected)
    _die("%s, %s, %s: %s", config->name, state->name, operation_names[op], report->error);
}

/* checking the files */

/* the number of records that may be in the file */
static void
_get_expected_total(const CrashedFile *file, gint64 *min, gint64 *max)
{
  static const gchar *const not_pushed_yet[] =
  {
    "write-record", "record-written", "sync-records", "records-synced", "rollback-header-partial",
    "record-rolled-back", NULL
  };
  static const gchar *const already_pushed[] =
  {
    "push-header-partial", "record-pushed", "file-truncated", NULL
  };
  gint64 total = file->report->next_seq - file->report->first_unacked;

  *min = *max = total;
  if (file->op == OP_PUSH)
    {
      if (!file->point)
        *min = *max = total + (file->report->result ? 1 : 0);
      else if (g_strv_contains(already_pushed, file->point))
        {
          *max = total + 1;
          /* the first record is only seen once the length is updated, but it is not acknowledged before that */
          if (total > 0 || strcmp(file->point, "push-header-partial") != 0)
            *min = total + 1;
        }
      else if (!g_strv_contains(not_pushed_yet, file->point))
        *max = total + 1;
    }
  else if (file->op == OP_ACK)
    {
      *min = total - 1;
      if (g_strcmp0(file->point, "ack-header-partial") != 0)
        *max = total - 1;
    }
}

static gboolean
_is_backlog_expected(const CrashedFile *file, gint64 total, gint64 backlog)
{
  gint64 before = file->report->in_backlog;

  switch (file->op)
    {
    case OP_POP:
    case OP_REMOVE:
      return backlog == before + 1 || (backlog == before && g_strcmp0(file->point, "record-popped") != 0);
    case OP_ACK:
      return backlog == before - (file->report->next_seq - file->report->first_unacked - total);
    case OP_REWIND:
      return backlog == 0 || (backlog == before && g_strcmp0(file->point, "backlog-rewound") != 0);
    default:
      return backlog == before;
    }
}

static void
_expect_next(guint32 seq)
{
  GString *record = g_string_new(NULL);

  if (!qdisk_pop_head(qdisk, record))
    _die("cannot read message %u", seq);

  gint64 found = _parse_record(record);
  if (found != seq)
    _die("found message %" G_GINT64_FORMAT " instead of %u", found, seq);

  g_string_free(record, TRUE);
  NEED(qdisk_ack_backlog(qdisk));
  qdisk_reset_file_if_empty(qdisk);
}

static void
_check_in_child(const CrashedFile *file, const gchar *filename)
{
  if (!_open_queue(filename))
    _die("cannot be loaded");
  if (qdisk_get_lost_messages(qdisk) != 0)
    _die("%" G_GINT64_FORMAT " messages reported as lost", qdisk_get_lost_messages(qdisk));

  gint64 min, max;
  _get_expected_total(file, &min, &max);
  gint64 backlog = qdisk_get_backlog_count(qdisk);
  gint64 total = qdisk_get_length(qdisk) + backlog;
  if (total < min || total > max)
    _die("%" G_GINT64_FORMAT " messages instead of %" G_GINT64_FORMAT "..%" G_GINT64_FORMAT, total, min, max);
  if (!_is_backlog_expected(file, total, backlog))
    _die("%" G_GINT64_FORMAT " messages in the backlog, it was %u before the operation", backlog,
         file->report->in_backlog);

  /* killed again right after it was loaded */
  _close_without_stop();
  if (!_open_queue(filename))
    _die("cannot be loaded for the second time");
  if (qdisk_get_backlog_count(qdisk) != backlog || qdisk_get_length(qdisk) + backlog != total)
    _die("changed when it was loaded for the second time");
  if (!qdisk_rewind_backlog(qdisk, backlog))
    _die("cannot rewind the backlog");

  /* new messages must be stored right after the old ones */
  guint32 new_messages = 0;
  while (new_messages < 3 && _push_seq(FIRST_NEW_SEQ + new_messages))
    new_messages++;

  guint32 first = file->op == OP_ACK ? file->report->next_seq - total : file->report->first_unacked;
  for (gint64 i = 0; i < total; i++)
    _expect_next(first + i);

  /* go around the file more than once */
  for (guint32 i = 0; i < 50; i++)
    {
      if (i >= new_messages && !_push_seq(FIRST_NEW_SEQ + i))
        _die("cannot push after reading everything");
      _expect_next(FIRST_NEW_SEQ + i);
    }
  if (qdisk_get_length(qdisk) != 0 || qdisk_get_backlog_count(qdisk) != 0 || WRITE_HEAD != BEGINNING)
    _die("not empty at the end");

  NEED(_stop());
  qdisk_free(qdisk);
  if (!_open_queue(filename) || qdisk_get_length(qdisk) != 0 || qdisk_get_lost_messages(qdisk) != 0)
    _die("not empty after a clean restart");
  NEED(_stop());
  _exit(0);
}

static void
_copy_file(const gchar *from, const gchar *to)
{
  gchar *content;
  gsize len;

  NEED(g_file_get_contents(from, &content, &len, NULL));
  NEED(g_file_set_contents(to, content, len, NULL));
  g_free(content);
}

static gboolean
_check(const CrashedFile *file, const gchar *filename, gboolean show_messages)
{
  gchar *copy = g_strdup_printf("%s.copy", filename);
  _copy_file(filename, copy);

  pid_t pid = _fork();
  if (pid == 0)
    {
      _enter_child(show_messages);
      _check_in_child(file, copy);
    }

  gint status = _wait_for(pid);
  unlink(copy);
  g_free(copy);
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* creating the files */

typedef struct _Results
{
  const gchar *directory;
  gboolean keep;
  gchar *work_file;
  gint files;
  gint wrong;
} Results;

static Point *
_get_point(const gchar *name)
{
  Point *point = g_hash_table_lookup(points, name);

  if (!point)
    _die("Unknown point, it is not in %s: %s", QDISK_SOURCE, name);
  return point;
}

static void
_save_file(const Results *results, const gchar *name)
{
  gchar *directory = g_build_filename(results->directory, config->name, NULL);
  gchar *filename = g_build_filename(directory, name, NULL);

  NEED(g_mkdir_with_parents(directory, 0755) == 0);
  _copy_file(results->work_file, filename);
  g_free(filename);
  g_free(directory);
}

static void
_crash_and_check(Results *results, const State *state, Operation op, gint crash, gint fail, const Report *passed)
{
  _run_operation(state, op, results->work_file, crash, fail);

  /* the check uses the report too */
  Report crashed = *report;
  CrashedFile file = { .state = state, .op = op, .report = &crashed };
  if (crash == AFTER_THE_OPERATION)
    NEED(crashed.finished);
  else
    {
      NEED(!crashed.finished && crashed.hits == crash + 1 && strcmp(crashed.hit[crash], passed->hit[crash]) == 0);
      file.point = crashed.hit[crash];
      _get_point(file.point)->files++;
    }

  gchar *failed = fail == NEVER ? g_strdup("") : g_strdup_printf("failed-%02d-%s.", fail, passed->hit[fail]);
  gchar *name = g_strdup_printf("%s.%s.%s%02d-%s.rqf", state->name, operation_names[op], failed,
                                file.point ? crash : crashed.hits, file.point ? : "after-the-operation");

  results->files++;
  gboolean usable = _check(&file, results->work_file, FALSE);
  if (!usable)
    {
      results->wrong++;
      printf("WRONG %s/%s: %s\n", config->name, name, report->error);
      _check(&file, results->work_file, TRUE);
    }
  if (!usable || results->keep)
    _save_file(results, name);

  g_free(name);
  g_free(failed);
}

static void
_check_operation(Results *results, const State *state, Operation op)
{
  _run_operation(state, op, results->work_file, NEVER, NEVER);
  Report passed = *report;

  for (gint i = 0; i < passed.hits; i++)
    _crash_and_check(results, state, op, i, NEVER, &passed);

  for (gint i = 0; i < passed.hits; i++)
    {
      if (!_get_point(passed.hit[i])->can_fail)
        continue;

      _run_operation(state, op, results->work_file, NEVER, i);
      Report passed_with_failure = *report;
      for (gint j = i + 1; j < passed_with_failure.hits; j++)
        _crash_and_check(results, state, op, j, i, &passed_with_failure);
      _crash_and_check(results, state, op, AFTER_THE_OPERATION, i, &passed_with_failure);
    }
}

static void
_check_config(Results *results)
{
  gint files_before = results->files;
  gint wrong_before = results->wrong;

  disk_queue_options_set_default_options(&options);
  disk_queue_options_reliable_set(&options, TRUE);
  disk_queue_options_capacity_bytes_set(&options, MIN_CAPACITY_BYTES);
  disk_queue_options_set_truncate_size_ratio(&options, config->truncate ? 0 : 1);
  disk_queue_options_set_fsync(&options, config->use_fsync);
  disk_queue_options_set_prealloc(&options, FALSE);

  for (gsize i = 0; i < G_N_ELEMENTS(states); i++)
    {
      for (Operation op = 0; op < OP_MAX; op++)
        _check_operation(results, &states[i], op);
    }

  disk_queue_options_destroy(&options);
  printf("%s: %d files, %d wrong\n", config->name, results->files - files_before, results->wrong - wrong_before);
}

/* points */

static void
_load_points(void)
{
  gchar *source;
  if (!g_file_get_contents(QDISK_SOURCE, &source, NULL, NULL))
    _die("Cannot read %s", QDISK_SOURCE);

  points = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);

  GMatchInfo *match;
  GRegex *regex = g_regex_new("QDISK_(CRASH|FAIL)_POINT\\(self, \"([^\"]+)\"\\)", 0, 0, NULL);
  for (g_regex_match(regex, source, 0, &match); g_match_info_matches(match); g_match_info_next(match, NULL))
    {
      gchar *type = g_match_info_fetch(match, 1);
      gchar *name = g_match_info_fetch(match, 2);
      Point *point = g_new0(Point, 1);

      point->can_fail = strcmp(type, "FAIL") == 0;
      g_free(type);
      if (g_hash_table_contains(points, name))
        _die("Two points have the same name in %s: %s", QDISK_SOURCE, name);
      g_hash_table_insert(points, name, point);
    }
  g_match_info_free(match);
  g_regex_unref(regex);
  g_free(source);

  NEED(g_hash_table_size(points) > 0);
}

static gboolean
_are_all_points_reached(void)
{
  gboolean result = TRUE;
  GList *names = g_list_sort(g_hash_table_get_keys(points), (GCompareFunc) strcmp);

  printf("\nFiles for each point:\n");
  for (GList *l = names; l; l = l->next)
    {
      const gchar *name = (const gchar *) l->data;
      gint files = _get_point(name)->files;

      printf("%6d %s%s\n", files, name, files ? "" : "   NOT REACHED");
      if (!files)
        result = FALSE;
    }
  g_list_free(names);
  return result;
}

/* tens of thousands of syncs would take minutes on a real disk */
static gchar *
_create_work_directory(void)
{
  gchar *directory = g_strdup("/dev/shm/qdisk-crash-files-XXXXXX");

  if (!g_mkdtemp(directory))
    {
      g_free(directory);
      directory = g_dir_make_tmp("qdisk-crash-files-XXXXXX", NULL);
      NEED(directory);
    }
  return directory;
}

int
main(int argc, char *argv[])
{
  Results results = { 0 };

  if (argc == 3 && strcmp(argv[1], "--keep") == 0)
    results.keep = TRUE;
  else if (argc != 2 || argv[1][0] == '-')
    _die("Usage: %s [--keep] <directory for the saved files>", argv[0]);
  results.directory = argv[argc - 1];

  app_startup();
  _load_points();
  report = mmap(NULL, sizeof(*report), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  NEED(report != MAP_FAILED);

  gchar *work_directory = _create_work_directory();
  results.work_file = g_build_filename(work_directory, "crashed.rqf", NULL);

  for (gsize i = 0; i < G_N_ELEMENTS(configs); i++)
    {
      config = &configs[i];
      _check_config(&results);
    }

  unlink(results.work_file);
  rmdir(work_directory);
  g_free(results.work_file);
  g_free(work_directory);

  gboolean all_reached = _are_all_points_reached();
  g_hash_table_unref(points);
  app_shutdown();

  printf("\n%d files, %d wrong%s\n", results.files, results.wrong, all_reached ? "" : ", there are points not reached");
  if (results.wrong || results.keep)
    printf("The files are saved to %s\n", results.directory);
  return results.wrong == 0 && all_reached ? 0 : 1;
}

#else

int
main(int argc, char *argv[])
{
  fprintf(stderr, "The crash points of the queue are only compiled in with --enable-debug\n");
  return 1;
}

#endif
