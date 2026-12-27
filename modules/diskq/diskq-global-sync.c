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

#include "diskq-global-sync.h"
#include "apphook.h"
#include "fdhelpers.h"
#include "messages.h"
#include "qdisk.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * The header of a queue file tells if it was stopped cleanly, so that its records do not have to be checked at the next
 * start.  This has to be true even after a power loss, therefore:
 *
 *   - the mark has to disappear from the disk before new messages are stored, and
 *   - the records have to be on the disk before the file is marked again.
 *
 * With fsync(yes) each file takes care of this on its own.  Otherwise there is one sync for all files, as syncing them
 * one by one would take long with many queues:
 *
 *   - after the configuration was initialized, at startup or reload: the queues are open, but no messages are processed
 *     yet, and
 *   - at shutdown, when all queues are stopped.
 *
 * A queue may be opened between these too, e.g. for a new file of a file() destination with macros in its name.  There
 * the kernel writes the header in its own time, usually within 30 seconds.
 *
 * Without syncfs() we cannot tell when the files are on the disk.  They are never marked then, so their records are
 * checked at every start.
 */

static GMutex lock;
static GHashTable *dirs_to_sync;
static GHashTable *stopped_files;

/* must be called with the lock held */
static void
_add_dir_of_file(const gchar *filename)
{
  if (!dirs_to_sync)
    dirs_to_sync = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

  g_hash_table_add(dirs_to_sync, g_path_get_dirname(filename));
}

/* the header has changed, it is not marked as stopped cleanly anymore */
void
diskq_global_sync_file_started(const gchar *filename)
{
  g_mutex_lock(&lock);
  _add_dir_of_file(filename);
  g_mutex_unlock(&lock);
}

/* the file has to be marked as stopped cleanly, once it is on the disk */
void
diskq_global_sync_file_stopped(const gchar *filename)
{
  g_mutex_lock(&lock);
  _add_dir_of_file(filename);
  if (!stopped_files)
    stopped_files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_hash_table_add(stopped_files, g_strdup(filename));
  g_mutex_unlock(&lock);
}

/* Call this before using a file.  Returns TRUE if it was stopped cleanly, but there was no sync since then. */
gboolean
diskq_global_sync_forget_stopped_file(const gchar *filename)
{
  g_mutex_lock(&lock);
  gboolean found = stopped_files && g_hash_table_remove(stopped_files, filename);
  g_mutex_unlock(&lock);

  return found;
}

static gboolean
_is_synced(const GArray *synced_devices, dev_t device)
{
  for (guint i = 0; i < synced_devices->len; i++)
    {
      if (g_array_index(synced_devices, dev_t, i) == device)
        return TRUE;
    }
  return FALSE;
}

static gboolean
_sync_filesystem_of_dir(const gchar *dir, GArray *synced_devices)
{
  gboolean success = FALSE;
  struct stat st;

  gint fd = open(dir, O_RDONLY | O_CLOEXEC);
  if (fd < 0 || fstat(fd, &st) < 0)
    goto exit;

  success = _is_synced(synced_devices, st.st_dev) || g_fd_sync_filesystem(fd);
  if (success)
    g_array_append_val(synced_devices, st.st_dev);

exit:
  /* a missing syncfs() is not an error, see above */
  if (!success && errno != ENOSYS)
    msg_error("Error syncing disk-queue files, the messages in them may be damaged at a power loss",
              evt_tag_str("dir", dir),
              evt_tag_error("error"));
  if (fd >= 0)
    close(fd);
  return success;
}

static gboolean
_sync_filesystems(void)
{
  gboolean success = TRUE;
  GArray *synced_devices = g_array_new(FALSE, FALSE, sizeof(dev_t));
  GHashTableIter iter;
  gpointer dir;

  g_hash_table_iter_init(&iter, dirs_to_sync);
  while (g_hash_table_iter_next(&iter, &dir, NULL))
    {
      if (!_sync_filesystem_of_dir((const gchar *) dir, synced_devices))
        success = FALSE;
    }

  g_array_free(synced_devices, TRUE);
  return success;
}

static void
_mark_stopped_files(void)
{
  GHashTableIter iter;
  gpointer filename;

  g_hash_table_iter_init(&iter, stopped_files);
  while (g_hash_table_iter_next(&iter, &filename, NULL))
    qdisk_mark_file_as_stopped_cleanly((const gchar *) filename);
}

/* Returns TRUE if the files are on the disk.  Does nothing if no queue was started or stopped since the last call. */
gboolean
diskq_global_sync_run(void)
{
  gboolean success = TRUE;

  g_mutex_lock(&lock);

  if (dirs_to_sync)
    success = _sync_filesystems();

  /* without the mark the records are checked at the next start */
  if (stopped_files && success)
    _mark_stopped_files();

  g_clear_pointer(&dirs_to_sync, g_hash_table_destroy);
  g_clear_pointer(&stopped_files, g_hash_table_destroy);

  g_mutex_unlock(&lock);

  return success;
}

static void
_sync_hook(gint type, gpointer user_data)
{
  diskq_global_sync_run();
}

void
diskq_global_sync_init(void)
{
  static gboolean initialized = FALSE;

  if (initialized)
    return;

  register_application_hook(AH_CONFIG_CHANGED, _sync_hook, NULL, AHM_RUN_REPEAT);
  register_application_hook(AH_SHUTDOWN, _sync_hook, NULL, AHM_RUN_ONCE);

  initialized = TRUE;
}
