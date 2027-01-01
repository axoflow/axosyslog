/*
 * Copyright (c) 2002-2016 Balabit
 * Copyright (c) 2016 Viktor Juhasz <viktor.juhasz@balabit.com>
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

#include "qdisk.h"
#include "diskq-global-sync.h"
#include "logpipe.h"
#include "messages.h"
#include "serialize.h"
#include "logmsg/logmsg-serialize.h"
#include "stats/stats-registry.h"
#include "reloc.h"
#include "compat/lfs.h"
#include "scratch-buffers.h"
#include "str-utils.h"
#include "fdhelpers.h"
#include "pathutils.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/file.h>

/* MADV_RANDOM not defined on legacy Linux systems. Could be removed in the
 * future, when support for Glibc 2.1.X drops.*/
#ifndef MADV_RANDOM
#define MADV_RANDOM 1
#endif

#define MAX_RECORD_LENGTH 100 * 1024 * 1024

#define PATH_QDISK              PATH_LOCALSTATEDIR

#define QDISK_HDR_VERSION_CURRENT 4

#define QDISK_FILENAME_PREFIX "syslog-ng-"
#define QDISK_FILENAME_IDX_FMT "%05d"
#define QDISK_FILENAME_IDX_EXAMPLE "00000"

#define QDISK_FILENAME_REL_EXT ".rqf"
#define QDISK_FILENAME_REL_FORMAT QDISK_FILENAME_PREFIX QDISK_FILENAME_IDX_FMT QDISK_FILENAME_REL_EXT
#define QDISK_FILENAME_REL_EXAMPLE QDISK_FILENAME_PREFIX QDISK_FILENAME_IDX_EXAMPLE QDISK_FILENAME_REL_EXT

#define QDISK_FILENAME_NON_REL_EXT ".qf"
#define QDISK_FILENAME_NON_REL_FMT QDISK_FILENAME_PREFIX QDISK_FILENAME_IDX_FMT QDISK_FILENAME_NON_REL_EXT
#define QDISK_FILENAME_NON_REL_EXAMPLE QDISK_FILENAME_PREFIX QDISK_FILENAME_IDX_EXAMPLE QDISK_FILENAME_NON_REL_EXT

#define DIRLOCK_FILENAME "syslog-ng-disk-buffer.dirlock"

#define LOCK_TIMEOUT_SEC 5
#define LOCK_RETRY_DELAY_USEC (100 * 1000)

static GMutex filename_lock;

struct _QDisk
{
  gchar *filename;
  const gchar *file_id;
  gint fd;
  gint64 cached_file_size;
  QDiskFileHeader *hdr;
  DiskQueueOptions *options;

  /* number of messages missing from the file when it was loaded */
  gint64 lost_messages;
  /* a record could not be read, see _check_records() */
  gboolean damaged;
  /* the file could not be opened, as another process has it locked */
  gboolean in_use;
  /* the file was stopped cleanly, but it is not marked yet, see diskq-global-sync.c */
  gboolean stopped_by_this_process;

  /* fsync(yes) only: heads in the header that was last synced to the disk,
   * a power loss may take us back to these */
  struct
  {
    gint64 backlog_head;
    gint64 write_head;
  } synced;

#if SYSLOG_NG_ENABLE_DEBUG
  QDiskDebugHook debug_hook;
  gpointer debug_hook_user_data;
#endif
};

/* The header is updated through a mapping, so its fields must change in the
 * order we have them in the code, even if we are killed between two of them. */
#define _keep_order_of_updates() __asm__ __volatile__ ("" : : : "memory")

/* see QDiskDebugHook in the header */
#if SYSLOG_NG_ENABLE_DEBUG

void
qdisk_set_debug_hook(QDisk *self, QDiskDebugHook hook, gpointer user_data)
{
  self->debug_hook = hook;
  self->debug_hook_user_data = user_data;
}

static gboolean
_run_debug_hook(QDisk *self, const gchar *point)
{
  if (!self->debug_hook || self->debug_hook(self, point, self->debug_hook_user_data))
    return TRUE;

  errno = EIO;
  return FALSE;
}

#define QDISK_CRASH_POINT(self, point) \
  do \
    { \
      _keep_order_of_updates(); \
      _run_debug_hook(self, point); \
    } \
  while (0)
#define QDISK_FAIL_POINT(self, point) (!_run_debug_hook(self, point))

#else

#define QDISK_CRASH_POINT(self, point) _keep_order_of_updates()
#define QDISK_FAIL_POINT(self, point) (FALSE)

#endif

#define QDISK_ERROR qdisk_error_quark()
#define QDISK_ERROR_SERIALIZE 0
#define QDISK_ERROR_DESERIALIZE 1

GQuark
qdisk_error_quark(void)
{
  static GQuark q = 0;

  if (q == 0)
    q = g_quark_from_static_string("qdisk-error");

  return q;
}

static gboolean
pwrite_strict(gint fd, const void *buf, size_t count, off_t offset)
{
  ssize_t written = pwrite(fd, buf, count, offset);
  gboolean result = TRUE;
  if (written != count)
    {
      if (written != -1)
        {
          msg_error("Short write while writing disk buffer",
                    evt_tag_int("bytes_to_write", count),
                    evt_tag_int("bytes_written", written));
          errno = ENOSPC;
        }
      result = FALSE;
    }
  return result;
}


/*
 * fsync(yes)
 *
 * The kernel writes the header and the records back in any order, so after a
 * power loss we may find the header last synced with newer records or a newer
 * header with the records last synced.  Both have to be usable, therefore:
 *
 *   - a record is synced before the header starts to refer to it, and
 *   - the header is synced before we overwrite or truncate anything that the
 *     header on the disk still refers to.
 */

static inline gboolean
_is_fsync_enabled(QDisk *self)
{
  return self->options->use_fsync && !self->options->read_only;
}

static inline void
_forget_synced_header(QDisk *self)
{
  /* the header on the disk may refer to anything */
  self->synced.backlog_head = QDISK_RESERVED_SPACE;
  self->synced.write_head = G_MAXINT64;

  /* A failed sync may leave the page of the header clean, without writing it to the disk.  Make it dirty again,
   * otherwise the next msync() has nothing to write, and succeeds. */
  volatile gint64 *write_head = &self->hdr->write_head;
  *write_head = *write_head;
}

static gboolean
_sync_records(QDisk *self)
{
  if (QDISK_FAIL_POINT(self, "sync-records") || !g_fd_datasync(self->fd))
    {
      msg_error("Error syncing disk-queue file",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      _forget_synced_header(self);
      return FALSE;
    }

  /* the records are on the disk, the header may or may not be */
  QDISK_CRASH_POINT(self, "records-synced");
  return TRUE;
}

static gboolean
_sync_header(QDisk *self)
{
  if (QDISK_FAIL_POINT(self, "sync-header") || msync((void *) self->hdr, sizeof(QDiskFileHeader), MS_SYNC) < 0)
    {
      msg_error("Error syncing the header of disk-queue file",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      _forget_synced_header(self);
      return FALSE;
    }

  self->synced.backlog_head = self->hdr->backlog_head;
  self->synced.write_head = self->hdr->write_head;
  QDISK_CRASH_POINT(self, "header-synced");
  return TRUE;
}

static inline gboolean
_does_synced_header_refer_to(QDisk *self, gint64 start, gint64 end)
{
  if (self->synced.backlog_head == self->synced.write_head)
    return FALSE;

  if (self->synced.backlog_head < self->synced.write_head)
    return start < self->synced.write_head && end > self->synced.backlog_head;

  return start < self->synced.write_head || end > self->synced.backlog_head;
}

static gboolean
_sync_header_if_range_is_referenced(QDisk *self, gint64 start, gint64 end)
{
  if (!_does_synced_header_refer_to(self, start, end))
    return TRUE;

  return _sync_header(self);
}

static void
_sync_directory(QDisk *self)
{
  if (!sync_directory_of_file(self->filename))
    msg_warning("Error syncing the directory of disk-queue file, a new file may disappear at a power loss",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
}

/* Failures are not fatal here: the header is synced again before the first
 * push, which fails if the error persists. */
static void
_sync_whole_file(QDisk *self)
{
  _forget_synced_header(self);

  if (_sync_records(self))
    _sync_header(self);
  _sync_directory(self);
}

static inline gboolean
_has_position_reached_max_size(QDisk *self, gint64 position)
{
  return position >= self->hdr->capacity_bytes;
}

static inline guint64
_correct_position_if_max_size_is_reached(QDisk *self, gint64 position)
{
  if (G_UNLIKELY(self->hdr->use_v1_wrap_condition))
    {
      gboolean position_is_eof = position >= self->cached_file_size;
      if (position_is_eof)
        {
          position = QDISK_RESERVED_SPACE;
          self->hdr->use_v1_wrap_condition = FALSE;
        }
      return position;
    }

  if (_has_position_reached_max_size(self, position))
    {
      position = QDISK_RESERVED_SPACE;
    }
  return position;
}

static gboolean
_create_path(const gchar *filename)
{
  FilePermOptions fpermoptions;
  file_perm_options_defaults(&fpermoptions);
  return file_perm_options_create_containing_directory(&fpermoptions, filename);
}

static gboolean
_create_file(const gchar *filename)
{
  g_assert(filename);

  if (!_create_path(filename))
    {
      msg_error("Error creating dir for disk-queue file",
                evt_tag_str("filename", filename),
                evt_tag_error("error"));
      return FALSE;
    }

  gint fd = open(filename, O_RDWR | O_LARGEFILE | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0)
    {
      msg_error("Error creating disk-queue file",
                evt_tag_str("filename", filename),
                evt_tag_error("error"));
      return FALSE;
    }

  close(fd);
  return TRUE;
}

static gboolean
_grab_dirlock(const gchar *dir, gint *fd)
{
  gchar *dirlock_file_path = g_build_path(G_DIR_SEPARATOR_S, dir, DIRLOCK_FILENAME, NULL);

  if (!_create_path(dirlock_file_path))
    {
      msg_error("Error creating dir for disk-buffer dirlock file",
                evt_tag_str("filename", dirlock_file_path),
                evt_tag_error("error"));
      g_free(dirlock_file_path);
      return FALSE;
    }

  g_mutex_lock(&filename_lock);

  *fd = open(dirlock_file_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (*fd < 0)
    {
      msg_error("Failed to open disk-buffer dirlock file",
                evt_tag_str("filename", dirlock_file_path),
                evt_tag_error("error"));
      g_mutex_unlock(&filename_lock);
      g_free(dirlock_file_path);
      return FALSE;
    }

  if (flock(*fd, LOCK_EX) < 0)
    {
      msg_error("Failed to grab disk-buffer dirlock",
                evt_tag_str("filename", dirlock_file_path),
                evt_tag_error("error"));
      close(*fd);
      g_mutex_unlock(&filename_lock);
      g_free(dirlock_file_path);
      return FALSE;
    }

  g_free(dirlock_file_path);
  return TRUE;
}

static void
_release_dirlock(gint fd)
{
  flock(fd, LOCK_UN);
  g_mutex_unlock(&filename_lock);
  close(fd);
}

gchar *
qdisk_get_next_filename(const gchar *dir, gboolean reliable)
{
  gint dirlock_fd = -1;
  if (!_grab_dirlock(dir, &dirlock_fd))
    return NULL;

  gchar *filename = NULL;
  for (gint i = 0; i < 10000; i++)
    {
      gchar filename_buffer[256];
      g_snprintf(filename_buffer, sizeof(filename_buffer),
                 reliable ? QDISK_FILENAME_REL_FORMAT : QDISK_FILENAME_NON_REL_FMT, i);

      filename = g_build_path(G_DIR_SEPARATOR_S, dir, filename_buffer, NULL);

      struct stat st;
      if (stat(filename, &st) < 0)
        break;

      g_free(filename);
      filename = NULL;
    }

  if (!filename)
    {
      msg_error("Error generating unique queue filename, not using disk queue");
      _release_dirlock(dirlock_fd);
      return NULL;
    }

  if (!_create_file(filename))
    {
      _release_dirlock(dirlock_fd);
      return NULL;
    }

  _release_dirlock(dirlock_fd);
  return filename;
}

gboolean
qdisk_is_file_a_disk_buffer_file(const gchar *filename)
{
  const gsize min_len = MIN(strlen(QDISK_FILENAME_REL_EXAMPLE), strlen(QDISK_FILENAME_NON_REL_EXAMPLE));
  const gsize prefix_len = strlen(QDISK_FILENAME_PREFIX);
  const gsize extension_start = strlen(QDISK_FILENAME_PREFIX QDISK_FILENAME_IDX_EXAMPLE);

  gsize len = strlen(filename);
  if (len < min_len)
    return FALSE;

  if (strncmp(filename, QDISK_FILENAME_PREFIX, prefix_len) != 0)
    return FALSE;

  for (gint i = prefix_len; i < extension_start; i++)
    {
      if (!ch_isdigit(filename[i]))
        return FALSE;
    }

  if (strncmp(&filename[extension_start], QDISK_FILENAME_REL_EXT, strlen(QDISK_FILENAME_REL_EXT)) != 0 &&
      strncmp(&filename[extension_start], QDISK_FILENAME_NON_REL_EXT, strlen(QDISK_FILENAME_NON_REL_EXT)) != 0)
    {
      return FALSE;
    }

  return TRUE;
}

gboolean
qdisk_is_disk_buffer_file_reliable(const gchar *filename, gboolean *reliable)
{
  const gsize extension_start = strlen(QDISK_FILENAME_PREFIX QDISK_FILENAME_IDX_EXAMPLE);

  if (strlen(filename) < extension_start + MIN(strlen(QDISK_FILENAME_REL_EXT), strlen(QDISK_FILENAME_NON_REL_EXT)))
    return FALSE;

  if (strncmp(&filename[extension_start], QDISK_FILENAME_REL_EXT, strlen(QDISK_FILENAME_REL_EXT)) == 0)
    {
      *reliable = TRUE;
      return TRUE;
    }

  if (strncmp(&filename[extension_start], QDISK_FILENAME_NON_REL_EXT, strlen(QDISK_FILENAME_NON_REL_EXT)) == 0)
    {
      *reliable = FALSE;
      return TRUE;
    }

  return FALSE;
}

gboolean
qdisk_started(QDisk *self)
{
  return self->fd >= 0;
}

static inline gboolean
_does_backlog_head_precede_write_head(QDisk *self)
{
  return self->hdr->backlog_head <= self->hdr->write_head;
}

static inline gboolean
_is_write_head_less_than_max_size(QDisk *self)
{
  return self->hdr->write_head < self->hdr->capacity_bytes;
}

static inline gboolean
_is_able_to_reset_write_head_to_beginning_of_qdisk(QDisk *self)
{
  return self->hdr->backlog_head != QDISK_RESERVED_SPACE;
}

static inline gboolean
_is_free_space_between_write_head_and_backlog_head(QDisk *self, gint msg_len)
{
  /* this forces 1 byte of empty space between backlog and write */
  return self->hdr->write_head + msg_len < self->hdr->backlog_head;
}

static inline gboolean
_is_free_space_at_the_beginning_of_qdisk(QDisk *self, gint msg_len)
{
  /* this forces 1 byte of empty space between backlog and the beginning */
  return QDISK_RESERVED_SPACE + msg_len < self->hdr->backlog_head;
}

gboolean
qdisk_is_file_empty(QDisk *self)
{
  return self->hdr->length == 0 && self->hdr->backlog_len == 0;
}

gboolean
qdisk_is_space_avail(QDisk *self, gint at_least)
{
  if (_does_backlog_head_precede_write_head(self))
    {
      /* no exact size-check is needed in this case, because writing after
       * capacity_bytes is allowed when the last message does not fit in
       */
      if (_is_write_head_less_than_max_size(self))
        return TRUE;

      /* exact size-check is needed as we have unread/unacked data after the write head
       * that is being reset
       */
      return _is_able_to_reset_write_head_to_beginning_of_qdisk(self)
             && _is_free_space_at_the_beginning_of_qdisk(self, at_least);
    }

  return _is_free_space_between_write_head_and_backlog_head(self, at_least);
}

static inline gboolean
_ftruncate_would_reduce_file(QDisk *self, gint64 expected_size)
{
  gint64 expected_size_change = expected_size - self->cached_file_size;
  return expected_size_change < 0;
}

static inline gboolean
_possible_size_reduction_reaches_truncate_threshold(QDisk *self, gint64 expected_size)
{
  gint64 possible_size_reduction = self->cached_file_size - expected_size;
  gint64 truncate_threshold = (gint64)(qdisk_get_maximum_size(self) * self->options->truncate_size_ratio);
  return possible_size_reduction >= truncate_threshold;
}

static void
_truncate_file(QDisk *self, gint64 expected_size)
{
  if (_is_fsync_enabled(self) && !_sync_header_if_range_is_referenced(self, expected_size, G_MAXINT64))
    return;

  msg_debug("Truncating queue file", evt_tag_str("filename", self->filename), evt_tag_long("new size", expected_size));

  if (!QDISK_FAIL_POINT(self, "truncate-file") && ftruncate(self->fd, (off_t) expected_size) == 0)
    {
      QDISK_CRASH_POINT(self, "file-truncated");
      self->cached_file_size = expected_size;
      return;
    }

  struct stat st;
  if (fstat(self->fd, &st) < 0)
    {
      msg_error("truncate file: cannot stat", evt_tag_error("error"));
    }
  else
    {
      self->cached_file_size = (gint64) st.st_size;
    }

  msg_error("Error truncating disk-queue file",
            evt_tag_error("error"),
            evt_tag_str("filename", self->filename),
            evt_tag_long("expected-size", expected_size),
            evt_tag_long("file-size", self->cached_file_size),
            evt_tag_int("fd", self->fd));
}

static void
_maybe_truncate_file(QDisk *self, gint64 expected_size)
{
  if (_ftruncate_would_reduce_file(self, expected_size) &&
      !_possible_size_reduction_reaches_truncate_threshold(self, expected_size) &&
      G_LIKELY(!self->hdr->use_v1_wrap_condition))
    {
      return;
    }

  _truncate_file(self, expected_size);
}

#ifndef SYSLOG_NG_HAVE_POSIX_FALLOCATE
static gint
_compat_preallocate(int fd, off_t offset, off_t len)
{
  enum { buf_size = QDISK_RESERVED_SPACE };
  gint64 buf_write_iterations = len / buf_size;
  gint64 additional_write_size = len - buf_write_iterations * buf_size;

  gchar buf[buf_size] = { 0 };
  off_t pos = offset;

  for (gint i = 0; i < buf_write_iterations; i++)
    {
      if (!pwrite_strict(fd, buf, buf_size, pos))
        return -1;
      pos += buf_size;
    }

  if (!pwrite_strict(fd, buf, additional_write_size, pos))
    return -1;

  g_assert(pos + additional_write_size == offset + len);

  return 0;
}
#endif

static gboolean
_preallocate_qdisk_file(QDisk *self, off_t size)
{
  /* a non-reliable queue leaves cached_file_size at the header size after load */
  struct stat st;
  if (fstat(self->fd, &st) < 0)
    {
      msg_error("Failed to preallocate queue file, cannot stat",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      return FALSE;
    }

  off_t offset = MAX((off_t) st.st_size, (off_t) QDISK_RESERVED_SPACE);
  if (offset >= size)
    {
      self->cached_file_size = offset;
      return TRUE;
    }

  msg_debug("Preallocating queue file",
            evt_tag_str("filename", self->filename),
            evt_tag_long("from", offset),
            evt_tag_long("size", size));

  gint result;

#ifdef SYSLOG_NG_HAVE_POSIX_FALLOCATE
  result = posix_fallocate(self->fd, offset, size - offset);
  if (result != 0)
    {
      errno = result;
      result = -1;
    }
#else
  result = _compat_preallocate(self->fd, offset, size - offset);
#endif

  if (result < 0)
    {
      msg_error("Failed to preallocate queue file",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      return FALSE;
    }

  self->cached_file_size = size;
  return TRUE;
}

static inline gboolean
_is_wrapped(QDisk *self)
{
  return self->hdr->backlog_head > self->hdr->read_head || self->hdr->read_head > self->hdr->write_head;
}

static inline gboolean
_is_capacity_bytes_change_pending(QDisk *self)
{
  return !self->options->read_only
         && self->options->capacity_bytes != -1
         && self->options->capacity_bytes != self->hdr->capacity_bytes;
}

/* The heads wrap at hdr->capacity_bytes, so it can only change while none of
 * them depends on the old boundary, that is while the file is not wrapped.
 *
 * A record may overshoot the boundary and the reader wraps only once it is
 * past the write head, so a larger boundary is safe as is.  A smaller one
 * must also lie at or past the write head, otherwise the reader would wrap
 * before it reaches the records beyond it.
 *
 * Returns FALSE while a change stays pending.
 */
static gboolean
_apply_pending_capacity_bytes_change(QDisk *self)
{
  if (self->hdr->use_v1_wrap_condition || _is_wrapped(self))
    return FALSE;

  gint64 old_capacity_bytes = self->hdr->capacity_bytes;
  gint64 new_capacity_bytes = self->options->capacity_bytes;
  EVTTAG *preallocation = NULL;

  if (new_capacity_bytes < old_capacity_bytes)
    {
      if (self->hdr->write_head > new_capacity_bytes)
        return FALSE;

      struct stat st;
      if (fstat(self->fd, &st) == 0 && st.st_size > new_capacity_bytes)
        _truncate_file(self, new_capacity_bytes);
    }
  else if (self->options->prealloc && !_preallocate_qdisk_file(self, new_capacity_bytes))
    {
      preallocation = evt_tag_str("preallocation", "failed");
    }

  self->hdr->capacity_bytes = new_capacity_bytes;

  msg_info("Changed the capacity-bytes() of disk-buffer file",
           evt_tag_str("filename", self->filename),
           evt_tag_long("old_capacity_bytes", old_capacity_bytes),
           evt_tag_long("new_capacity_bytes", new_capacity_bytes),
           preallocation);
  return TRUE;
}

static void
_log_pending_capacity_bytes_change(QDisk *self)
{
  msg_warning("capacity-bytes() changed, the new value will take effect once the disk-buffer content allows it",
              evt_tag_str("filename", self->filename),
              evt_tag_long("active_capacity_bytes", self->hdr->capacity_bytes),
              evt_tag_long("pending_capacity_bytes", self->options->capacity_bytes));
}

void
qdisk_update_capacity_bytes_if_needed(QDisk *self)
{
  if (_is_capacity_bytes_change_pending(self))
    {
      if (!_apply_pending_capacity_bytes_change(self))
        _log_pending_capacity_bytes_change(self);
    }
}

static inline gint64
qdisk_get_lowest_used_queue_offset(QDisk *self)
{
  gint64 lowest_offset = G_MAXINT64;

  if (self->hdr->front_cache_pos.ofs > 0)
    lowest_offset = MIN(lowest_offset, self->hdr->front_cache_pos.ofs);

  if (self->hdr->backlog_pos.ofs > 0)
    lowest_offset = MIN(lowest_offset, self->hdr->backlog_pos.ofs);

  if (self->hdr->flow_control_window_pos.ofs > 0)
    lowest_offset = MIN(lowest_offset, self->hdr->flow_control_window_pos.ofs);

  return lowest_offset < G_MAXINT64 ? lowest_offset : 0;
}

static void
_maybe_truncate_file_to_minimal(QDisk *self)
{
  if (qdisk_is_file_empty(self))
    {
      _maybe_truncate_file(self, QDISK_RESERVED_SPACE);
      return;
    }

  gint64 file_end_offset = qdisk_get_lowest_used_queue_offset(self);
  if (file_end_offset <= QDISK_RESERVED_SPACE)
    return;

  _maybe_truncate_file(self, file_end_offset);
}

gint64
qdisk_get_max_useful_space(QDisk *self)
{
  return qdisk_get_maximum_size(self) - QDISK_RESERVED_SPACE;
}

gint64
qdisk_get_empty_space(QDisk *self)
{
  gint64 wpos = qdisk_get_writer_head(self);
  gint64 bpos = qdisk_get_backlog_head(self);
  gint64 capacity_bytes = qdisk_get_maximum_size(self);

  if (wpos < capacity_bytes && bpos < capacity_bytes)
    {
      if (wpos < bpos)
        {
          // 0   RESERVED    W   B         DBS   FS
          // |---|-----------|---|---------|-----|
          //                  ^^^
          return bpos - wpos;
        }
      else if (bpos < wpos)
        {
          // 0   RESERVED    B   W         DBS   FS
          // |---|--- ... ---|---|---------|-----|
          //      ^^^^^^^^^^^     ^^^^^^^^^
          return (bpos - QDISK_RESERVED_SPACE) + (capacity_bytes - wpos);
        }
      else
        {
          // 0   RESERVED            B=W   DBS   FS
          // |---|------- ... -------|-----|-----|
          //      ^^^^^^^^^^^^^^^^^^^^^^^^^
          g_assert(self->hdr->length == 0);
          return capacity_bytes - QDISK_RESERVED_SPACE;
        }
    }
  else if (wpos >= capacity_bytes && bpos >= capacity_bytes)
    {
      if (wpos < bpos)
        {
          // 0   RESERVED          DBS   W   B   FS
          // |---|------ ... ------|-----|---|---|
          //
          // or
          //
          // 0   RESERVED          DBS=W     B   FS
          // |---|------ ... ------|---------|---|
          return 0;
        }
      else if (bpos < wpos)
        {
          // 0   RESERVED          DBS   B   W   FS
          // |---|------ ... ------|-----|---|---|
          //      ^^^^^^^^^^^^^^^^^
          //
          // or
          //
          // 0   RESERVED          DBS=B     W   FS
          // |---|------ ... ------|---------|---|
          //      ^^^^^^^^^^^^^^^^^
          return capacity_bytes - QDISK_RESERVED_SPACE;
        }
      else
        {
          // 0   RESERVED          DBS   B=W     FS
          // |---|------ ... ------|-----|-------|
          //      ^^^^^^^^^^^^^^^^^
          //
          // or
          //
          // 0   RESERVED          DBS=B=W       FS
          // |---|------ ... ------|-------------|
          //      ^^^^^^^^^^^^^^^^^
          g_assert(self->hdr->length == 0);
          return capacity_bytes - QDISK_RESERVED_SPACE;
        }
    }
  else if ((wpos >= capacity_bytes && bpos < capacity_bytes) || (bpos >= capacity_bytes && wpos < capacity_bytes))
    {
      if (wpos < bpos)
        {
          // 0   RESERVED      W        DBS   B   FS
          // |---|---- ... ----|--------|-----|---|
          //                    ^^^^^^^^
          //
          // or
          //
          // 0   RESERVED      W        DBS=B     FS
          // |---|---- ... ----|--------|---------|
          //                    ^^^^^^^^
          return capacity_bytes - wpos;
        }
      else if (bpos < wpos)
        {
          // 0   RESERVED      B        DBS   W   FS
          // |---|---- ... ----|--------|-----|---|
          //      ^^^^^^^^^^^^^
          //
          // or
          //
          // 0   RESERVED      B        DBS=W     FS
          // |---|---- ... ----|--------|---------|
          //      ^^^^^^^^^^^^^
          return bpos - QDISK_RESERVED_SPACE;
        }
      else
        {
          /* Not possible by the laws of logic :) */
          g_assert_not_reached();
        }
    }
  else
    {
      /* Not possible by the laws of logic :) */
      g_assert_not_reached();
    }
}

gint64
qdisk_get_used_useful_space(QDisk *self)
{
  return qdisk_get_max_useful_space(self) - qdisk_get_empty_space(self);
}

static inline gboolean
_could_not_wrap_write_head_last_push_but_now_can(QDisk *self)
{
  return _has_position_reached_max_size(self, self->hdr->write_head)
         && _is_able_to_reset_write_head_to_beginning_of_qdisk(self);
}

gint64
qdisk_get_next_tail_position(QDisk *self)
{
  if (_could_not_wrap_write_head_last_push_but_now_can(self))
    return QDISK_RESERVED_SPACE;

  return self->hdr->write_head;
}

gboolean
qdisk_push_tail(QDisk *self, GString *record)
{
  if (!qdisk_started(self))
    return FALSE;

  if (_could_not_wrap_write_head_last_push_but_now_can(self))
    {
      /*
       * We can safely move the write_head to the beginning, but still
       * not sure, if this message will have space. We move the write_head
       * then check the available space compared to the new position.
       */
      self->hdr->write_head = QDISK_RESERVED_SPACE;
      QDISK_CRASH_POINT(self, "write-head-wrapped-before-push");
    }

  if (!qdisk_is_space_avail(self, record->len))
    return FALSE;

  gint64 record_position = self->hdr->write_head;

  if (_is_fsync_enabled(self) &&
      !_sync_header_if_range_is_referenced(self, record_position, record_position + record->len))
    return FALSE;

  if (QDISK_FAIL_POINT(self, "write-record") ||
      !pwrite_strict(self->fd, record->str, record->len, record_position))
    {
      msg_error("Error writing disk-queue file",
                evt_tag_error("error"));
      return FALSE;
    }

  /* the header does not refer to the record yet */
  QDISK_CRASH_POINT(self, "record-written");

  if (_is_fsync_enabled(self) && !_sync_records(self))
    return FALSE;

  /* keep these together, truncating the file below may sync the header */
  self->hdr->write_head = record_position + record->len;
  QDISK_CRASH_POINT(self, "push-header-partial");
  self->hdr->length++;
  QDISK_CRASH_POINT(self, "record-pushed");

  /* NOTE: we only wrap around if the read head is before the write,
   * otherwise we'd truncate the data the read head is still processing, e.g.
   *
   * start                limit       file size
   *   |                     |           |
   *       ^ read         ^write
   *
   * We can truncate in the scenario above, once we surpass the limit,
   * however if this is the case:
   *
   * start                limit       file size
   *   |                     |           |
   *                      ^write    ^read
   *
   * In this case cannot wrap around, even if the limit is surpassed, as
   * in that case data still unprocessed by the read head would be lost.
   * This can happen if the size of the queue file got decreased while
   * it still had more data.
   * */

  /* NOTE: if these were equal, that'd mean the queue is empty, so we spoiled something */
  g_assert(self->hdr->write_head != self->hdr->backlog_head);

  if (self->hdr->write_head > MAX(self->hdr->backlog_head, self->hdr->read_head))
    {
      if (self->cached_file_size > self->hdr->write_head)
        {
          _maybe_truncate_file(self, self->hdr->write_head);
        }
      else
        {
          self->cached_file_size = self->hdr->write_head;
        }

      if (_has_position_reached_max_size(self, self->hdr->write_head)
          && _is_able_to_reset_write_head_to_beginning_of_qdisk(self))
        {
          /* we were appending to the file, we are over the limit, and space
           * is available before the read head. truncate and wrap.
           *
           * Otherwise try to wrap again in the beginning of the next push.
           *
           * This way we guarantee, that only a part of 1 message is written after
           * capacity_bytes.
           */
          self->hdr->write_head = QDISK_RESERVED_SPACE;
          QDISK_CRASH_POINT(self, "write-head-wrapped-after-push");
        }
    }

  if (_is_fsync_enabled(self) && !_sync_header(self))
    {
      self->hdr->write_head = record_position;
      QDISK_CRASH_POINT(self, "rollback-header-partial");
      self->hdr->length--;
      QDISK_CRASH_POINT(self, "record-rolled-back");
      return FALSE;
    }

  return TRUE;
}

static inline gssize
_read_record_length_from_disk(QDisk *self, gint64 position, guint32 *record_length)
{
  gssize bytes_read = pread(self->fd, (gchar *)record_length, sizeof(guint32), position);

  *record_length = GUINT32_FROM_BE(*record_length);

  return bytes_read;
}

static inline gboolean
_is_record_length_reached_hard_limit(guint32 record_length)
{
  return record_length > MAX_RECORD_LENGTH;
}

static inline gssize
_is_record_length_valid(QDisk *self, gssize bytes_read, guint32 record_length, gint64 position)
{
  if (bytes_read != sizeof(record_length))
    {
      msg_error("Error reading disk-queue file, cannot read record-length",
                evt_tag_str("error", bytes_read < 0 ? g_strerror(errno) : "short read"),
                evt_tag_str("filename", self->filename),
                evt_tag_long("offset", position));
      return FALSE;
    }

  if (_is_record_length_reached_hard_limit(record_length))
    {
      msg_warning("Disk-queue file contains possibly invalid record-length",
                  evt_tag_int("rec_length", record_length),
                  evt_tag_str("filename", self->filename),
                  evt_tag_long("offset", position));
      return FALSE;
    }

  if (record_length == 0)
    {
      msg_error("Disk-queue file contains empty record",
                evt_tag_int("rec_length", record_length),
                evt_tag_str("filename", self->filename),
                evt_tag_long("offset", position));
      return FALSE;
    }

  return TRUE;
}

static inline gboolean
_try_reading_record_length(QDisk *self, gint64 position, guint32 *record_length)
{
  guint32 read_record_length;
  gssize bytes_read = _read_record_length_from_disk(self, position, &read_record_length);

  if (!_is_record_length_valid(self, bytes_read, read_record_length, position))
    {
      self->damaged = TRUE;
      return FALSE;
    }

  *record_length = read_record_length;
  return TRUE;
}

static inline gboolean
_read_record_from_disk(QDisk *self, gint64 position, GString *record, guint32 record_length)
{
  g_string_set_size(record, record_length);

  gssize bytes_read = pread(self->fd, record->str, record_length, position + sizeof(record_length));
  if (bytes_read != record_length)
    {
      self->damaged = TRUE;
      msg_error("Error reading disk-queue file",
                evt_tag_str("filename", self->filename),
                evt_tag_str("error", bytes_read < 0 ? g_strerror(errno) : "short read"),
                evt_tag_int("expected read length", record_length),
                evt_tag_int("actually read", bytes_read));
      return FALSE;
    }

  return TRUE;
}

static inline void
_maybe_apply_non_reliable_corrections(QDisk *self)
{
  if (self->options->reliable)
    return;

  qdisk_empty_backlog(self);
  if (!self->options->read_only)
    qdisk_reset_file_if_empty(self);
  if (G_UNLIKELY(_is_capacity_bytes_change_pending(self)))
    _apply_pending_capacity_bytes_change(self);
}


static inline void
_update_position_after_read(QDisk *self, guint32 record_length, gint64 *position)
{
  gint64 new_position = *position + record_length + sizeof(record_length);

  if (new_position > self->hdr->write_head)
    new_position = _correct_position_if_max_size_is_reached(self, new_position);

  *position = new_position;
}

gint64
qdisk_get_next_head_position(QDisk *self)
{
  gint64 next_read_head_position = self->hdr->read_head;
  if (next_read_head_position > self->hdr->write_head)
    next_read_head_position = _correct_position_if_max_size_is_reached(self, next_read_head_position);

  return next_read_head_position;
}

gboolean
qdisk_peek_head(QDisk *self, GString *record)
{
  if (self->hdr->read_head == self->hdr->write_head)
    return FALSE;

  if (self->hdr->read_head > self->hdr->write_head)
    self->hdr->read_head = _correct_position_if_max_size_is_reached(self, self->hdr->read_head);

  guint32 record_length;
  if (!_try_reading_record_length(self, self->hdr->read_head, &record_length))
    return FALSE;

  if (!_read_record_from_disk(self, self->hdr->read_head, record, record_length))
    return FALSE;

  return TRUE;
}

/* The sum of the two lengths must not be less than the number of records in
 * the file at any point, see _check_records(). */
static inline void
_move_message_to_backlog(QDisk *self)
{
  self->hdr->backlog_len++;
  QDISK_CRASH_POINT(self, "backlog-header-partial");
  self->hdr->length--;
  QDISK_CRASH_POINT(self, "record-popped");
}

gboolean
qdisk_pop_head(QDisk *self, GString *record)
{
  if (self->hdr->read_head == self->hdr->write_head)
    return FALSE;

  if (self->hdr->read_head > self->hdr->write_head)
    self->hdr->read_head = _correct_position_if_max_size_is_reached(self, self->hdr->read_head);

  guint32 record_length;
  if (!_try_reading_record_length(self, self->hdr->read_head, &record_length))
    return FALSE;

  if (!_read_record_from_disk(self, self->hdr->read_head, record, record_length))
    return FALSE;

  _update_position_after_read(self, record_length, &self->hdr->read_head);
  QDISK_CRASH_POINT(self, "pop-header-partial");
  _move_message_to_backlog(self);

  _maybe_apply_non_reliable_corrections(self);
  return TRUE;
}

static gboolean
_skip_record(QDisk *self, gint64 position, gint64 *new_position)
{
  if (position == self->hdr->write_head)
    return FALSE;

  if (position > self->hdr->write_head)
    position = _correct_position_if_max_size_is_reached(self, position);

  *new_position = position;

  guint32 record_length;
  if (!_try_reading_record_length(self, *new_position, &record_length))
    return FALSE;

  _update_position_after_read(self, record_length, new_position);
  return TRUE;
}

gboolean
qdisk_remove_head(QDisk *self)
{
  gboolean success = _skip_record(self, self->hdr->read_head, &self->hdr->read_head);

  if (success)
    {
      QDISK_CRASH_POINT(self, "remove-header-partial");
      _move_message_to_backlog(self);
      _maybe_apply_non_reliable_corrections(self);
    }

  return success;
}

gboolean
qdisk_ack_backlog(QDisk *self)
{
  if (self->hdr->backlog_len == 0)
    return FALSE;

  if (!_skip_record(self, self->hdr->backlog_head, &self->hdr->backlog_head))
    {
      msg_error("Error acking in disk-queue file", evt_tag_str("filename", qdisk_get_filename(self)));
      return FALSE;
    }

  QDISK_CRASH_POINT(self, "ack-header-partial");
  self->hdr->backlog_len--;
  QDISK_CRASH_POINT(self, "record-acked");
  if (G_UNLIKELY(_is_capacity_bytes_change_pending(self)))
    _apply_pending_capacity_bytes_change(self);
  return TRUE;
}


gboolean
qdisk_rewind_backlog(QDisk *self, guint rewind_count)
{
  if (rewind_count > self->hdr->backlog_len)
    return FALSE;

  gint64 number_of_messages_stay_in_backlog = self->hdr->backlog_len - rewind_count;

  gint64 new_read_head = self->hdr->backlog_head;
  for (gint64 i = 0; i < number_of_messages_stay_in_backlog; i++)
    {
      if (!_skip_record(self, new_read_head, &new_read_head))
        {
          msg_error("Error rewinding backlog in disk-queue file",
                    evt_tag_str("filename", qdisk_get_filename(self)));
          return FALSE;
        }
    }

  /* the order matters the same way as in _move_message_to_backlog() */
  self->hdr->length = self->hdr->length + rewind_count;
  QDISK_CRASH_POINT(self, "rewind-header-partial-1");
  self->hdr->read_head = new_read_head;
  QDISK_CRASH_POINT(self, "rewind-header-partial-2");
  self->hdr->backlog_len = number_of_messages_stay_in_backlog;
  QDISK_CRASH_POINT(self, "backlog-rewound");
  return TRUE;
}

void
qdisk_empty_backlog(QDisk *self)
{
  self->hdr->backlog_head = self->hdr->read_head;
  self->hdr->backlog_len = 0;
}

static gboolean
_overwrite_with_real_record_length(GString *serialized)
{
  guint32 record_length = GUINT32_TO_BE(serialized->len - sizeof(guint32));
  if (record_length == 0)
    return FALSE;

  g_string_overwrite_len(serialized, 0, (gchar *) &record_length, sizeof(guint32));
  return TRUE;
}

gboolean
qdisk_serialize(GString *serialized, QDiskSerializeFunc serialize_func, gpointer user_data, GError **error)
{
  SerializeArchive *sa = serialize_string_archive_new(serialized);

  /* Leave space for the real record_length for later */
  if (!serialize_write_uint32(sa, 0))
    {
      g_set_error(error, QDISK_ERROR, QDISK_ERROR_SERIALIZE, "failed to write record length");
      goto exit;
    }

  if (!serialize_func(sa, user_data))
    {
      g_set_error(error, QDISK_ERROR, QDISK_ERROR_SERIALIZE, "failed to serialize data");
      goto exit;
    }

  if (!_overwrite_with_real_record_length(serialized))
    {
      g_set_error(error, QDISK_ERROR, QDISK_ERROR_SERIALIZE, "serializable data is empty");
      goto exit;
    }

exit:
  serialize_archive_free(sa);
  return *error == NULL;
}

gboolean
qdisk_deserialize(GString *serialized, QDiskDeSerializeFunc deserialize_func, gpointer user_data, GError **error)
{
  SerializeArchive *sa = serialize_string_archive_new(serialized);

  if (!deserialize_func(sa, user_data))
    {
      g_set_error(error, QDISK_ERROR, QDISK_ERROR_DESERIALIZE, "failed to deserialize data");
      goto exit;
    }

exit:
  serialize_archive_free(sa);
  return *error == NULL;
}

static FILE *
_create_stream(QDisk *self, gint64 offset)
{
  int fd_copy = fcntl(self->fd, F_DUPFD_CLOEXEC, 0);
  FILE *f = fdopen(fd_copy, "r");
  if (!f)
    {
      msg_error("Error opening file stream",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      close(fd_copy);
      return NULL;
    }

  if (fseek(f, offset, SEEK_SET) != 0)
    {
      msg_error("diskq-serializer: error while seeking in file stream",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      fclose(f);
      return NULL;
    }

  return f;
}

static gboolean
_load_queue(QDisk *self,
            QDiskMemoryQueueType type, QDiskMemQLoadFunc func, gpointer user_data,
            gint64 q_ofs, guint32 q_len, guint32 q_count)
{
  if (q_ofs)
    {
      FILE *f = _create_stream(self, q_ofs);
      if (!f)
        return FALSE;

      SerializeArchive *sa = serialize_file_archive_new(f);
      for (guint32 i = 0; i < q_count; i++)
        {
          LogMessage *msg;

          msg = log_msg_deserialize(sa);
          if (msg)
            {
              func(type, msg, user_data);
            }
          else
            {
              msg_error("Error reading message from disk-queue file (maybe corrupted file) some messages will be lost",
                        evt_tag_str("filename", self->filename),
                        evt_tag_long("num_of_messages", q_count),
                        evt_tag_long("invalid_index", i),
                        evt_tag_int("lost_messages", q_count - i));
              self->lost_messages += q_count - i;
              log_msg_unref(msg);
              break;
            }
        }
      serialize_archive_free(sa);
      if (fclose(f) != 0)
        msg_warning("Error closing file stream",
                    evt_tag_str("filename", self->filename),
                    evt_tag_error("error"));
    }
  return TRUE;
}

static gboolean
_try_to_load_queue(QDisk *self,
                   QDiskMemoryQueueType qtype, QDiskMemQLoadFunc func, gpointer user_data,
                   QDiskQueuePosition *pos, gchar *type)
{
  gint64 ofs;
  guint32 count, len;

  count = pos->count;
  len = pos->len;
  ofs = pos->ofs;

  if (!(ofs > 0 && ofs < self->hdr->write_head))
    {
      if (!_load_queue(self, qtype, func, user_data, ofs, len, count))
        return !self->options->read_only;
    }
  else
    {
      msg_error("Inconsistent header data in disk-queue file, ignoring queue",
                evt_tag_str("filename", self->filename),
                evt_tag_long("write_head", self->hdr->write_head),
                evt_tag_str("type", type),
                evt_tag_long("ofs", ofs),
                evt_tag_long("qdisk_length",  self->hdr->length));
    }

  return TRUE;
}

static gboolean
_load_non_reliable_queues(QDisk *self, QDiskMemQLoadFunc func, gpointer user_data)
{
  if (!_try_to_load_queue(self, QDISK_MQ_FRONT_CACHE, func, user_data, &self->hdr->front_cache_pos, "front_cache"))
    return FALSE;
  if (!_try_to_load_queue(self, QDISK_MQ_BACKLOG, func, user_data, &self->hdr->backlog_pos, "backlog"))
    return FALSE;
  if (!_try_to_load_queue(self, QDISK_MQ_FLOW_CONTROL_WINDOW, func, user_data, &self->hdr->flow_control_window_pos,
                          "flow_control_window"))
    return FALSE;

  return TRUE;
}

#define _clear(obj) memset(&obj, 0, sizeof(obj));

static void
_reset_queue_pointers(QDisk *self)
{
  _clear(self->hdr->front_cache_pos);
  _clear(self->hdr->backlog_pos);
  _clear(self->hdr->flow_control_window_pos);
};

static inline gboolean
_has_to_check_records(QDisk *self)
{
  /* we do not know for sure where the file wraps with use_v1_wrap_condition */
  return !self->options->read_only && !self->hdr->stopped_cleanly && !self->stopped_by_this_process &&
         !self->hdr->use_v1_wrap_condition;
}

static gboolean
qdisk_header_is_inconsistent(QDisk *self)
{
  if (self->hdr->read_head < QDISK_RESERVED_SPACE || self->hdr->write_head < QDISK_RESERVED_SPACE)
    return TRUE;

  /* _check_records() fixes the length */
  return !_has_to_check_records(self) && self->hdr->read_head == self->hdr->write_head && self->hdr->length != 0;
}

#define STRING_BUFFER_MEMORY_LIMIT (8 * 1024)
static inline gboolean
string_reached_memory_limit(GString *string)
{
  return (string->len >= STRING_BUFFER_MEMORY_LIMIT);
}

static gboolean
qdisk_write_serialized_string_to_file(QDisk *self, GString const *serialized, gint64 *offset)
{
  *offset = lseek(self->fd, 0, SEEK_END);
  if (!pwrite_strict(self->fd, serialized->str, serialized->len, *offset))
    {
      msg_error("Error writing in-memory buffer of disk-queue to disk",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      return FALSE;
    }
  return TRUE;
}

static gboolean
_save_queue(QDisk *self, QDiskMemoryQueueType type, QDiskMemQSaveFunc func, gpointer user_data,
            QDiskQueuePosition *q_pos)
{
  LogMessage *msg;
  SerializeArchive *sa;
  GString *serialized;
  gint64  current_offset = 0;
  gint64  queue_start_position = 0;
  guint32  count = 0;
  gint32  written_bytes = 0;
  gboolean success = FALSE;
  gpointer iter = NULL;

  serialized = g_string_sized_new(4096);
  sa = serialize_string_archive_new(serialized);

  while (func(type, &msg, &iter, user_data))
    {
      /* NOTE: we might have some flow-controlled events on front_cache, when
       * saving them to disk, we ack them, they are restored as
       * non-flow-controlled entries later, but then we've saved them to
       * disk anyway. */

      count++;
      log_msg_serialize(msg, sa, 0);
      log_msg_unref(msg);
      if (string_reached_memory_limit(serialized))
        {
          if (!qdisk_write_serialized_string_to_file(self, serialized, &current_offset))
            goto error;
          if (!queue_start_position)
            queue_start_position = current_offset;
          written_bytes += serialized->len;
          g_string_truncate(serialized, 0);
        }
    }
  if (serialized->len)
    {
      if (!qdisk_write_serialized_string_to_file(self, serialized, &current_offset))
        goto error;
      if (!queue_start_position)
        queue_start_position = current_offset;
      written_bytes += serialized->len;
    }

  if (count == 0)
    {
      q_pos->ofs = 0;
      q_pos->len = 0;
      q_pos->count = 0;
      g_string_free(serialized, TRUE);
      serialize_archive_free(sa);
      return TRUE;
    }
  q_pos->len = written_bytes;
  q_pos->ofs = queue_start_position;
  q_pos->count = count;
  success = TRUE;
error:
  g_string_free(serialized, TRUE);
  serialize_archive_free(sa);
  return success;
}

static gboolean
_save_state(QDisk *self, QDiskMemQSaveFunc func, gpointer user_data)
{
  QDiskQueuePosition front_cache_pos = { 0 };
  QDiskQueuePosition backlog_pos = { 0 };
  QDiskQueuePosition flow_control_window_pos = { 0 };

  if (func)
    {
      if (!_save_queue(self, QDISK_MQ_FRONT_CACHE, func, user_data, &front_cache_pos))
        return FALSE;

      if (!_save_queue(self, QDISK_MQ_BACKLOG, func, user_data, &backlog_pos))
        return FALSE;

      if (!_save_queue(self, QDISK_MQ_FLOW_CONTROL_WINDOW, func, user_data, &flow_control_window_pos))
        return FALSE;
    }

  memcpy(self->hdr->magic, self->file_id, sizeof(self->hdr->magic));

  self->hdr->front_cache_pos = front_cache_pos;
  self->hdr->backlog_pos = backlog_pos;
  self->hdr->flow_control_window_pos= flow_control_window_pos;

  return TRUE;
}

static void
_close_file(QDisk *self)
{
  if (self->hdr)
    {
      if (self->options->read_only)
        g_free(self->hdr);
      else
        munmap((void *) self->hdr, sizeof(QDiskFileHeader));

      self->hdr = NULL;
    }

  if (self->fd != -1)
    {
      close(self->fd);
      self->fd = -1;
    }

  self->cached_file_size = 0;
}

static void
_ensure_header_byte_order(QDisk *self)
{
  if ((self->hdr->big_endian && G_BYTE_ORDER == G_LITTLE_ENDIAN) ||
      (!self->hdr->big_endian && G_BYTE_ORDER == G_BIG_ENDIAN))
    {
      self->hdr->read_head = GUINT64_SWAP_LE_BE(self->hdr->read_head);
      self->hdr->write_head = GUINT64_SWAP_LE_BE(self->hdr->write_head);
      self->hdr->length = GUINT64_SWAP_LE_BE(self->hdr->length);
      self->hdr->front_cache_pos.ofs = GUINT64_SWAP_LE_BE(self->hdr->front_cache_pos.ofs);
      self->hdr->front_cache_pos.len = GUINT32_SWAP_LE_BE(self->hdr->front_cache_pos.len);
      self->hdr->front_cache_pos.count = GUINT32_SWAP_LE_BE(self->hdr->front_cache_pos.count);
      self->hdr->backlog_pos.ofs = GUINT64_SWAP_LE_BE(self->hdr->backlog_pos.ofs);
      self->hdr->backlog_pos.len = GUINT32_SWAP_LE_BE(self->hdr->backlog_pos.len);
      self->hdr->backlog_pos.count = GUINT32_SWAP_LE_BE(self->hdr->backlog_pos.count);
      self->hdr->flow_control_window_pos.ofs = GUINT64_SWAP_LE_BE(self->hdr->flow_control_window_pos.ofs);
      self->hdr->flow_control_window_pos.len = GUINT32_SWAP_LE_BE(self->hdr->flow_control_window_pos.len);
      self->hdr->flow_control_window_pos.count = GUINT32_SWAP_LE_BE(self->hdr->flow_control_window_pos.count);
      self->hdr->backlog_head = GUINT64_SWAP_LE_BE(self->hdr->backlog_head);
      self->hdr->backlog_len = GUINT64_SWAP_LE_BE(self->hdr->backlog_len);
      self->hdr->capacity_bytes = GUINT64_SWAP_LE_BE(self->hdr->capacity_bytes);
      self->hdr->big_endian = (G_BYTE_ORDER == G_BIG_ENDIAN);
    }
}

/*
 * Everyone who changes a queue file has to lock it, so that two processes (another syslog-ng or dqtool) do not write it
 * at the same time.  Reading does not need the lock: the metrics and dqtool may read the file of a live queue.
 *
 * The lock is released when the file is closed, even if the process is killed.
 *
 * Returns FALSE if another process has the lock.
 */
gboolean
qdisk_lock_file(gint fd, const gchar *filename, gint timeout_sec)
{
  gint64 deadline = g_get_monotonic_time() + timeout_sec * G_USEC_PER_SEC;
  gboolean waiting = FALSE;

  while (flock(fd, LOCK_EX | LOCK_NB) < 0)
    {
      if (errno == EINTR)
        continue;

      if (errno != EWOULDBLOCK)
        {
          msg_warning("Cannot lock disk-queue file, make sure that it is not used by another process",
                      evt_tag_str("filename", filename),
                      evt_tag_error("error"));
          return TRUE;
        }

      if (g_get_monotonic_time() >= deadline)
        {
          msg_error("Disk-queue file is locked by another process",
                    evt_tag_str("filename", filename));
          return FALSE;
        }

      if (!waiting)
        {
          msg_warning("Disk-queue file is locked by another process, waiting for it",
                      evt_tag_str("filename", filename),
                      evt_tag_int("timeout", timeout_sec));
          waiting = TRUE;
        }
      g_usleep(LOCK_RETRY_DELAY_USEC);
    }

  return TRUE;
}

/* the previous owner of the lock may have moved or removed the file while we were waiting */
static gboolean
_is_file_still_there(const gchar *filename, const struct stat *opened)
{
  struct stat st;

  return stat(filename, &st) == 0 && st.st_dev == opened->st_dev && st.st_ino == opened->st_ino;
}

static gboolean
_open_file(QDisk *self, gint lock_timeout_sec)
{
  g_assert(self->filename);

  gboolean read_only = self->options->read_only;
  gint fd = open(self->filename, O_LARGEFILE | O_CLOEXEC | (read_only ? O_RDONLY : O_RDWR), 0600);
  if (fd < 0)
    {
      msg_error("Error opening disk-queue file",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      return FALSE;
    }

  if (!read_only && !qdisk_lock_file(fd, self->filename, lock_timeout_sec))
    {
      self->in_use = TRUE;
      goto error;
    }

  struct stat st;
  if (fstat(fd, &st) != 0)
    {
      msg_error("Error loading disk-queue file. Cannot stat",
                evt_tag_str("filename", self->filename),
                evt_tag_error("fstat error"));
      goto error;
    }

  if (!_is_file_still_there(self->filename, &st))
    {
      msg_error("Error opening disk-queue file, it was moved or removed by another process",
                evt_tag_str("filename", self->filename));
      goto error;
    }

  self->fd = fd;
  return TRUE;

error:
  close(fd);
  return FALSE;
}

static gboolean
_create_header(QDisk *self)
{
  QDiskFileHeader nulled_hdr;
  memset(&nulled_hdr, 0, sizeof(nulled_hdr));
  if (!pwrite_strict(self->fd, &nulled_hdr, sizeof(nulled_hdr), 0))
    {
      msg_error("Error occurred while allocating the header for a new queue file",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      return FALSE;
    }

  self->cached_file_size = QDISK_RESERVED_SPACE;

  self->hdr = (QDiskFileHeader *) mmap(0, sizeof(QDiskFileHeader), (PROT_READ | PROT_WRITE), MAP_SHARED, self->fd, 0);

  if (self->hdr == MAP_FAILED)
    {
      msg_error("Error returned by mmap", evt_tag_error("errno"));
      return FALSE;
    }

  madvise(self->hdr, sizeof(QDiskFileHeader), MADV_RANDOM);

  memcpy(self->hdr->magic, self->file_id, sizeof(self->hdr->magic));

  self->hdr->version = QDISK_HDR_VERSION_CURRENT;
  self->hdr->big_endian = (G_BYTE_ORDER == G_BIG_ENDIAN);

  self->hdr->read_head = QDISK_RESERVED_SPACE;
  self->hdr->write_head = QDISK_RESERVED_SPACE;
  self->hdr->backlog_head = QDISK_RESERVED_SPACE;
  self->hdr->backlog_len = 0;
  self->hdr->length = 0;
  self->hdr->use_v1_wrap_condition = FALSE;
  self->hdr->capacity_bytes = self->options->capacity_bytes;

  return TRUE;
}

static inline gboolean
_is_header_version_current(QDisk *self)
{
  return self->hdr->version == QDISK_HDR_VERSION_CURRENT;
}

static void
_upgrade_header(QDisk *self)
{
  if (self->hdr->version == 0)
    {
      self->hdr->big_endian = TRUE;
      qdisk_empty_backlog(self);
    }

  if (self->hdr->version < 2)
    {
      struct stat st;
      gboolean file_was_overwritten = (fstat(self->fd, &st) != 0 || st.st_size > self->hdr->capacity_bytes);
      self->hdr->use_v1_wrap_condition = file_was_overwritten;
    }

  if (self->hdr->version < 3)
    {
      self->hdr->capacity_bytes = self->options->capacity_bytes;
    }

  if (self->hdr->version < 4)
    {
      /* an older version changed the file since this was set, but it only knows about the version */
      self->hdr->stopped_cleanly = FALSE;
    }

  self->hdr->version = QDISK_HDR_VERSION_CURRENT;
}

static gboolean
_load_header(QDisk *self)
{
  QDiskFileHeader *hdr_mmapped = (QDiskFileHeader *) mmap(0, sizeof(QDiskFileHeader),
                                                          self->options->read_only ? (PROT_READ) : (PROT_READ | PROT_WRITE),
                                                          MAP_SHARED, self->fd, 0);
  if (hdr_mmapped == MAP_FAILED)
    {
      msg_error("Error returned by mmap", evt_tag_error("errno"));
      return FALSE;
    }

  madvise(hdr_mmapped, sizeof(QDiskFileHeader), MADV_RANDOM);

  if (self->options->read_only)
    {
      QDiskFileHeader *hdr_allocated = g_malloc(sizeof(QDiskFileHeader));
      memcpy(hdr_allocated, hdr_mmapped, sizeof(QDiskFileHeader));
      munmap(hdr_mmapped, sizeof(QDiskFileHeader));
      self->hdr = hdr_allocated;
    }
  else
    {
      self->hdr = hdr_mmapped;
    }

  if (!_is_header_version_current(self))
    _upgrade_header(self);

  _ensure_header_byte_order(self);

  if (memcmp(self->hdr->magic, self->file_id, 4) != 0)
    {
      msg_error("Error reading disk-queue file header. Invalid magic",
                evt_tag_str("filename", self->filename));
      return FALSE;
    }

  if (qdisk_header_is_inconsistent(self))
    {
      msg_error("Inconsistent header data in disk-queue file, ignoring",
                evt_tag_str("filename", self->filename),
                evt_tag_long("read_head", self->hdr->read_head),
                evt_tag_long("write_head", self->hdr->write_head),
                evt_tag_long("qdisk_length",  self->hdr->length));
      return FALSE;
    }

  return TRUE;
}

static gboolean
_load_state(QDisk *self, QDiskMemQLoadFunc func, gpointer user_data)
{
  if (!_load_header(self))
    return FALSE;

  if (!self->options->reliable)
    {
      g_assert(func);
      if (!_load_non_reliable_queues(self, func, user_data))
        return FALSE;

      self->cached_file_size = QDISK_RESERVED_SPACE;
      if (!self->options->read_only)
        {
          _maybe_truncate_file_to_minimal(self);
        }

      _reset_queue_pointers(self);
    }
  else
    {
      g_assert(func == NULL);

      struct stat st;
      fstat(self->fd, &st);
      self->cached_file_size = st.st_size;
    }

  return TRUE;
}

gboolean
_autodetect_capacity_bytes(QDisk *self)
{
  struct stat st;
  if (fstat(self->fd, &st) < 0)
    {
      msg_error("Autodetect capacity-bytes(): cannot stat",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));

      return FALSE;
    }

  if (qdisk_is_file_empty(self))
    {
      self->hdr->capacity_bytes = MAX(MIN_CAPACITY_BYTES, st.st_size);

      msg_debug("Autodetected empty disk-queue's capacity-bytes()",
                evt_tag_str("filename", self->filename),
                evt_tag_long("capacity_bytes", self->hdr->capacity_bytes));

      return TRUE;
    }

  if (self->hdr->write_head > MAX(self->hdr->backlog_head, self->hdr->read_head))
    {
      self->hdr->capacity_bytes = (gint64) st.st_size;

      msg_debug("Autodetected capacity-bytes()",
                evt_tag_str("filename", self->filename),
                evt_tag_long("capacity_bytes", self->hdr->capacity_bytes));

      return TRUE;
    }

  msg_error("Failed to autodetect capacity-bytes() as the disk-queue file is wrapped",
            evt_tag_str("filename", self->filename));

  return FALSE;
}

/*
 * Checking the records at load
 *
 * If the queue was not stopped cleanly, the file may be in the middle of an
 * update.  After a power loss the header may even refer to records that did
 * not reach the disk: the file is too short, or there are zeros or already
 * processed records in their place.
 *
 * The reader cannot get over such a part of the file, so anything pushed after
 * it would be lost too.  To avoid that, follow the records from the backlog
 * head, which has to take us exactly to the write head.  If it does not, move
 * the write head back to the end of the last good record.
 *
 * This needs a read for each record in the queue, so it is only done if the
 * queue was not stopped cleanly.
 */

/* where the reader continues once it is at this position */
static inline gint64
_wrap_position(QDisk *self, gint64 position)
{
  if (position > self->hdr->write_head && _has_position_reached_max_size(self, position))
    return QDISK_RESERVED_SPACE;

  return position;
}

static gboolean
_find_end_of_record(QDisk *self, gint64 position, gint64 file_size, gint64 *end)
{
  guint32 record_length;
  if (_read_record_length_from_disk(self, position, &record_length) != sizeof(record_length))
    return FALSE;

  if (record_length == 0 || _is_record_length_reached_hard_limit(record_length))
    return FALSE;

  *end = position + sizeof(record_length) + record_length;
  if (position < self->hdr->write_head && *end > self->hdr->write_head)
    return FALSE;

  return *end <= file_size;
}

static gboolean
_deserialize_and_drop_message(SerializeArchive *sa, gpointer user_data)
{
  LogMessage *msg = log_msg_deserialize(sa);
  if (!msg)
    return FALSE;

  log_msg_unref(msg);
  return TRUE;
}

/* The part of the record in its last disk block is missing, if it is all zeros.
 * A string cut like this can still be deserialized. */
static gboolean
_is_last_block_missing(const GString *record, gint64 end)
{
  const gint block_size = 4096;
  /* a record may have this many zeros at its end: the terminating NUL of a string and padding */
  const gint max_padding = 8;

  gsize len_in_last_block = MIN((gsize) (end % block_size), record->len);
  if (len_in_last_block <= max_padding)
    return FALSE;

  for (gsize i = record->len - len_in_last_block; i < record->len; i++)
    {
      if (record->str[i])
        return FALSE;
    }
  return TRUE;
}

static gboolean
_is_record_content_valid(QDisk *self, gint64 position, gint64 end)
{
  GString *record = g_string_new(NULL);
  GError *error = NULL;
  gboolean valid = _read_record_from_disk(self, position, record, end - position - sizeof(guint32)) &&
                   !_is_last_block_missing(record, end) &&
                   qdisk_deserialize(record, _deserialize_and_drop_message, NULL, &error);

  g_clear_error(&error);
  g_string_free(record, TRUE);
  return valid;
}

/* The lengths are first: if we are stopped after that, the file is empty, so the heads are reset at the next load.
 * Otherwise we would follow old records from the backlog head. */
static void
_reset_heads(QDisk *self)
{
  self->hdr->length = 0;
  QDISK_CRASH_POINT(self, "recovered-empty-header-partial-1");
  self->hdr->backlog_len = 0;
  QDISK_CRASH_POINT(self, "recovered-empty-header-partial-2");
  self->hdr->read_head = QDISK_RESERVED_SPACE;
  QDISK_CRASH_POINT(self, "recovered-empty-header-partial-3");
  self->hdr->write_head = QDISK_RESERVED_SPACE;
  QDISK_CRASH_POINT(self, "recovered-empty-header-partial-4");
  self->hdr->backlog_head = QDISK_RESERVED_SPACE;
}

typedef struct _RecordChain
{
  gint64 messages;
  gint64 end;

  /* number of messages before the read head, -1 if the read head is not at a record */
  gint64 backlog_len;

  gint64 last_record;
  gint64 last_record_end;
  gboolean damaged;
} RecordChain;

static void
_follow_records(QDisk *self, gint64 backlog_head, gint64 read_head, gint64 file_size, RecordChain *chain)
{
  *chain = (RecordChain)
  {
    .end = backlog_head, .backlog_len = -1
  };

  while (TRUE)
    {
      if (chain->end == read_head)
        chain->backlog_len = chain->messages;

      if (chain->end == self->hdr->write_head)
        return;

      gint64 record_end;
      if (!_find_end_of_record(self, chain->end, file_size, &record_end))
        {
          chain->damaged = TRUE;
          return;
        }

      chain->last_record = chain->end;
      chain->last_record_end = record_end;
      chain->end = _wrap_position(self, record_end);
      chain->messages++;
    }
}

static void
_check_records(QDisk *self)
{
  if (qdisk_is_file_empty(self))
    {
      /* we may have been stopped while resetting the heads, or while pushing the first record, which is
       * not acknowledged yet */
      _reset_heads(self);
      return;
    }

  struct stat st;
  if (fstat(self->fd, &st) < 0)
    {
      msg_error("Error checking disk-queue file, cannot stat",
                evt_tag_str("filename", self->filename),
                evt_tag_error("error"));
      return;
    }

  gint64 stored_messages = self->hdr->length + self->hdr->backlog_len;
  msg_info("Disk-queue file was not stopped cleanly, checking its messages",
           evt_tag_str("filename", self->filename),
           evt_tag_long("number_of_messages", stored_messages));

  gint64 backlog_head = _wrap_position(self, self->hdr->backlog_head);
  gint64 read_head = _wrap_position(self, self->hdr->read_head);
  RecordChain chain;
  _follow_records(self, backlog_head, read_head, st.st_size, &chain);

  if (chain.damaged)
    {
      gint64 damaged_position = chain.end;

      if (chain.messages > 0 && !_is_record_content_valid(self, chain.last_record, chain.last_record_end))
        {
          /* the damaged part starts within this record */
          chain.end = chain.last_record;
          chain.messages--;
        }

      if (chain.backlog_len < 0 || chain.backlog_len > chain.messages)
        {
          read_head = chain.end;
          chain.backlog_len = chain.messages;
        }

      gint64 lost_messages = MAX(stored_messages - chain.messages, 0);
      self->lost_messages += lost_messages;
      msg_error("Disk-queue file is damaged, probably by a power loss, keeping the messages before the damaged part",
                evt_tag_str("filename", self->filename),
                evt_tag_long("offset", damaged_position),
                evt_tag_long("kept_messages", chain.messages),
                evt_tag_long("lost_messages", lost_messages));
    }
  else if (chain.backlog_len < 0)
    {
      /* we do not know what was processed, deliver everything again */
      read_head = backlog_head;
      chain.backlog_len = 0;
    }

  if (chain.messages == 0)
    {
      _reset_heads(self);
      return;
    }

  self->hdr->backlog_head = backlog_head;
  QDISK_CRASH_POINT(self, "recovered-header-partial-1");
  self->hdr->read_head = read_head;
  QDISK_CRASH_POINT(self, "recovered-header-partial-2");
  self->hdr->write_head = chain.end;
  QDISK_CRASH_POINT(self, "recovered-header-partial-3");
  self->hdr->backlog_len = chain.backlog_len;
  QDISK_CRASH_POINT(self, "recovered-header-partial-4");
  self->hdr->length = chain.messages - chain.backlog_len;
}

static void
_mark_file_in_use(QDisk *self)
{
  gboolean stopped_cleanly = self->hdr->stopped_cleanly;

  self->hdr->stopped_cleanly = FALSE;

  if (_is_fsync_enabled(self))
    _sync_whole_file(self);
  else if (stopped_cleanly)
    diskq_global_sync_file_started(self->filename);
}

static void
_mark_file_as_stopped_cleanly(QDisk *self)
{
  if (self->damaged)
    return;

  if (!_is_fsync_enabled(self))
    diskq_global_sync_file_stopped(self->filename);
  else if (_sync_records(self))
    self->hdr->stopped_cleanly = TRUE;
}

/* The records must be on the disk by now.  The mark is not synced: if it is lost, the records are checked at the next
 * start. */
gboolean
qdisk_mark_file_as_stopped_cleanly(const gchar *filename)
{
  const guint8 stopped_cleanly = TRUE;
  gint fd = open(filename, O_LARGEFILE | O_CLOEXEC | O_RDWR);
  if (fd < 0)
    return FALSE;

  gboolean success = qdisk_lock_file(fd, filename, 0) &&
                     pwrite(fd, &stopped_cleanly, sizeof(stopped_cleanly),
                            offsetof(QDiskFileHeader, stopped_cleanly)) == sizeof(stopped_cleanly);
  close(fd);
  return success;
}

static gboolean
_load_qdisk_file(QDisk *self, QDiskMemQLoadFunc func, gpointer user_data)
{
  if (!_open_file(self, LOCK_TIMEOUT_SEC))
    goto error;

  if (!_load_state(self, func, user_data))
    goto error;

  if (self->hdr->capacity_bytes == -1 && !_autodetect_capacity_bytes(self))
    goto error;

  if (_has_to_check_records(self))
    _check_records(self);

  /* must precede the capacity change, which may truncate the file */
  if (!self->options->read_only)
    _mark_file_in_use(self);

  qdisk_update_capacity_bytes_if_needed(self);

  return TRUE;

error:
  _close_file(self);
  return FALSE;
}

static gboolean
_init_qdisk_file(QDisk *self)
{
  if (!_create_header(self))
    return FALSE;

  if (self->options->prealloc && !_preallocate_qdisk_file(self, self->options->capacity_bytes))
    return FALSE;

  if (_is_fsync_enabled(self))
    _sync_whole_file(self);

  return TRUE;
}

static gboolean
_create_qdisk_file(QDisk *self)
{
  if (self->options->read_only)
    return FALSE;

  if (self->options->capacity_bytes == -1)
    {
      msg_error("capacity-bytes for new disk-queue files must be set");
      return FALSE;
    }

  if (!_create_file(self->filename))
    goto error;

  if (!_open_file(self, LOCK_TIMEOUT_SEC))
    goto error;

  if (!_init_qdisk_file(self))
    goto error;

  return TRUE;

error:
  _close_file(self);
  return FALSE;
}

static gboolean
_init_qdisk_file_from_empty_file(QDisk *self)
{
  /* this is a new file, there is nothing to wait for, the caller can use another one */
  if (!_open_file(self, 0))
    goto error;

  if (!_init_qdisk_file(self))
    goto error;

  return TRUE;

error:
  _close_file(self);
  return FALSE;
}

gboolean
qdisk_load_hdr(QDisk *self)
{
  g_assert(!qdisk_started(self));
  g_assert(self->filename);

  struct stat st;
  gboolean file_exists = stat(self->filename, &st) != -1;
  if (!file_exists || (st.st_size == 0))
    return FALSE;
  if (!_open_file(self, LOCK_TIMEOUT_SEC))
    goto error;

  if (!_load_header(self))
    goto error;

  self->cached_file_size = st.st_size;

  return TRUE;
error:
  _close_file(self);
  return FALSE;
}

gboolean
qdisk_unload_hdr(QDisk *self)
{
  g_assert(self->filename);

  _close_file(self);
  return TRUE;
}

gboolean
qdisk_start(QDisk *self, QDiskMemQLoadFunc func, gpointer user_data)
{
  g_assert(!qdisk_started(self));
  g_assert(self->filename);

  self->lost_messages = 0;
  self->damaged = FALSE;
  self->in_use = FALSE;
  self->stopped_by_this_process = !self->options->read_only && diskq_global_sync_forget_stopped_file(self->filename);

  struct stat st;
  gboolean file_exists = stat(self->filename, &st) != -1;

  if (!file_exists)
    return _create_qdisk_file(self);

  if (st.st_size != 0)
    return _load_qdisk_file(self, func, user_data);

  return _init_qdisk_file_from_empty_file(self);
}

gboolean
qdisk_stop(QDisk *self, QDiskMemQSaveFunc func, gpointer user_data)
{
  gboolean result = TRUE;

  if (!self->options->read_only)
    {
      result = _save_state(self, func, user_data);
      if (result)
        _mark_file_as_stopped_cleanly(self);
    }

  _close_file(self);

  return result;
}

void
qdisk_reset_file_if_empty(QDisk *self)
{
  if (!qdisk_is_file_empty(self))
    return;

  self->hdr->read_head = QDISK_RESERVED_SPACE;
  QDISK_CRASH_POINT(self, "reset-header-partial-1");
  self->hdr->write_head = QDISK_RESERVED_SPACE;
  QDISK_CRASH_POINT(self, "reset-header-partial-2");
  self->hdr->backlog_head = QDISK_RESERVED_SPACE;
  QDISK_CRASH_POINT(self, "empty-file-reset");

  _maybe_truncate_file(self, QDISK_RESERVED_SPACE);
  self->hdr->use_v1_wrap_condition = FALSE;
  if (G_UNLIKELY(_is_capacity_bytes_change_pending(self)))
    _apply_pending_capacity_bytes_change(self);
}

DiskQueueOptions *
qdisk_get_options(QDisk *self)
{
  return self->options;
}

gint64
qdisk_get_hdr_total_length(QDisk *self)
{
  return self->hdr->length +
         self->hdr->backlog_pos.count +
         self->hdr->front_cache_pos.count +
         self->hdr->flow_control_window_pos.count;
}


gint64
qdisk_get_length(QDisk *self)
{
  return self->hdr->length;
}

/* qdisk_start() failed because of another process */
gboolean
qdisk_is_in_use(QDisk *self)
{
  return self->in_use;
}

gint64
qdisk_get_lost_messages(QDisk *self)
{
  return self->lost_messages;
}

gint64
qdisk_get_maximum_size(QDisk *self)
{
  return self->hdr->capacity_bytes;
}

const gchar *
qdisk_get_filename(QDisk *self)
{
  return self->filename;
}

gint64
qdisk_get_file_size(QDisk *self)
{
  return self->cached_file_size;
}

gint64
qdisk_get_writer_head(QDisk *self)
{
  return self->hdr->write_head;
}

gint64
qdisk_get_reader_head(QDisk *self)
{
  return self->hdr->read_head;
}

gint64
qdisk_get_backlog_head(QDisk *self)
{
  return self->hdr->backlog_head;
}

gint64
qdisk_get_backlog_count(QDisk *self)
{
  return self->hdr->backlog_len;
}

gint
qdisk_get_flow_control_window_bytes(QDisk *self)
{
  return self->options->flow_control_window_bytes;
}

gboolean
qdisk_is_read_only(QDisk *self)
{
  return self->options->read_only;
}

void
qdisk_free(QDisk *self)
{
  self->options = NULL;
  g_free(self->filename);
  g_free(self);
}

void
qdisk_set_options(QDisk *self, DiskQueueOptions *options)
{
  gboolean was_fsync_enabled = _is_fsync_enabled(self);

  self->options = options;

  /* the records that are already in the file were not synced */
  if (qdisk_started(self) && _is_fsync_enabled(self) && !was_fsync_enabled)
    _sync_whole_file(self);
}

gboolean
qdisk_is_compatible(QDisk *self, DiskQueueOptions *options)
{
  return (self->options->front_cache_size == options->front_cache_size &&
          self->options->reliable == options->reliable &&
          self->options->flow_control_window_bytes == options->flow_control_window_bytes);
}

QDisk *
qdisk_new(DiskQueueOptions *options, const gchar *file_id, const gchar *filename)
{
  QDisk *self = g_new0(QDisk, 1);

  self->fd = -1;
  self->cached_file_size = 0;
  self->options = options;

  self->file_id = file_id;
  self->filename = g_strdup(filename);

  return self;
}
