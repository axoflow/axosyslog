/*
 * Copyright (c) 2026 Axoflow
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

#include "file-monitor.h"
#include "apphook.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define TEST_MTIME 1700000000

static gchar *test_dir;
static gchar *test_file;
static gchar *test_file_tmp;
static FileMonitor *monitor;
static gint num_modified;
static gint num_deleted;

static gboolean
_count_events(const FileMonitorEvent *event, gpointer user_data)
{
  if (event->event == MODIFIED)
    num_modified++;
  else
    num_deleted++;
  return TRUE;
}

static void
_write_file(const gchar *filename, const gchar *content, time_t mtime_sec, glong mtime_nsec)
{
  struct timespec times[2] =
  {
    { .tv_sec = mtime_sec, .tv_nsec = mtime_nsec },
    { .tv_sec = mtime_sec, .tv_nsec = mtime_nsec },
  };

  gint fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  cr_assert(ge(int, fd, 0));
  cr_assert(eq(sz, write(fd, content, strlen(content)), strlen(content)));
  cr_assert(eq(int, futimens(fd, times), 0));
  close(fd);
}

static void
_overwrite_file_in_place(const gchar *content, time_t mtime_sec, glong mtime_nsec)
{
  _write_file(test_file, content, mtime_sec, mtime_nsec);
}

static void
_replace_file(const gchar *content, time_t mtime_sec, glong mtime_nsec)
{
  _write_file(test_file_tmp, content, mtime_sec, mtime_nsec);
  cr_assert(eq(int, rename(test_file_tmp, test_file), 0));
}

/* the same check that inotify events and the poll timer trigger */
static void
_check_file(void)
{
  file_monitor_start_and_check(monitor);
  file_monitor_stop(monitor);
}

Test(file_monitor, unchanged_file_is_reported_only_once)
{
  _replace_file("v1", TEST_MTIME, 0);

  _check_file();
  cr_assert(eq(int, num_modified, 1));

  _check_file();
  cr_assert(eq(int, num_modified, 1));
}

Test(file_monitor, file_replaced_within_the_same_second_is_reported)
{
  _replace_file("v1", TEST_MTIME, 100000000);
  _check_file();
  cr_assert(eq(int, num_modified, 1));

  _replace_file("v2", TEST_MTIME, 200000000);
  _check_file();
  cr_assert(eq(int, num_modified, 2));
}

Test(file_monitor, file_replaced_with_an_identical_mtime_is_reported)
{
  _replace_file("v1", TEST_MTIME, 0);
  _check_file();
  cr_assert(eq(int, num_modified, 1));

  _replace_file("v2", TEST_MTIME, 0);
  _check_file();
  cr_assert(eq(int, num_modified, 2));
}

Test(file_monitor, file_overwritten_in_place_within_the_same_second_is_reported)
{
  _replace_file("v1", TEST_MTIME, 100000000);
  _check_file();
  cr_assert(eq(int, num_modified, 1));

  _overwrite_file_in_place("v2", TEST_MTIME, 200000000);
  _check_file();
  cr_assert(eq(int, num_modified, 2));
}

Test(file_monitor, file_replaced_with_an_older_one_is_reported)
{
  _replace_file("v2", TEST_MTIME, 0);
  _check_file();
  cr_assert(eq(int, num_modified, 1));

  _replace_file("v1", TEST_MTIME - 3600, 0);
  _check_file();
  cr_assert(eq(int, num_modified, 2));
}

Test(file_monitor, file_recreated_after_deletion_is_reported)
{
  _replace_file("v1", TEST_MTIME, 0);
  _check_file();
  cr_assert(eq(int, num_modified, 1));

  cr_assert(eq(int, unlink(test_file), 0));
  _check_file();
  cr_assert(eq(int, num_deleted, 1));
  cr_assert(eq(int, num_modified, 1));

  _replace_file("v1", TEST_MTIME, 0);
  _check_file();
  cr_assert(eq(int, num_modified, 2));
}

static void
setup(void)
{
  app_startup();

  /* tests run in parallel, they can't share the files */
  test_dir = g_dir_make_tmp("test_file_monitor_XXXXXX", NULL);
  cr_assert(ne(ptr, test_dir, NULL));
  test_file = g_build_filename(test_dir, "monitored", NULL);
  test_file_tmp = g_build_filename(test_dir, "monitored.tmp", NULL);

  num_modified = 0;
  num_deleted = 0;
  monitor = file_monitor_new(test_file);
  file_monitor_add_watch(monitor, _count_events, NULL);
}

static void
teardown(void)
{
  file_monitor_free(monitor);
  unlink(test_file);
  rmdir(test_dir);
  g_free(test_file_tmp);
  g_free(test_file);
  g_free(test_dir);

  app_shutdown();
}

TestSuite(file_monitor, .init = setup, .fini = teardown);
