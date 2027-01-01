/*
 * Copyright (c) 2002-2012 Balabit
 * Copyright (c) 1998-2012 Balázs Scheidler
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
#include "fdhelpers.h"

#include <errno.h>
#include <unistd.h>
#include <fcntl.h>

gboolean
g_fd_set_nonblock(int fd, gboolean enable)
{
  int flags;

  if ((flags = fcntl(fd, F_GETFL)) == -1)
    return FALSE;
  if (enable)
    flags |= O_NONBLOCK;
  else
    flags &= ~O_NONBLOCK;

  if (fcntl(fd, F_SETFL, flags) < 0)
    {
      return FALSE;
    }
  return TRUE;
}

gboolean
g_fd_set_cloexec(int fd, gboolean enable)
{
  int flags;

  if ((flags = fcntl(fd, F_GETFD)) == -1)
    return FALSE;
  if (enable)
    flags |= FD_CLOEXEC;
  else
    flags &= ~FD_CLOEXEC;

  if (fcntl(fd, F_SETFD, flags) < 0)
    {
      return FALSE;
    }
  return TRUE;
}

/* Wait until the contents of the file are on the disk, including what was
 * written through a shared mapping. */
gboolean
g_fd_datasync(int fd)
{
#if SYSLOG_NG_HAVE_DECL_FDATASYNC
  return fdatasync(fd) == 0;
#else
  return fsync(fd) == 0;
#endif
}

/* Wait until everything is on the disk in the filesystem of this file, no
 * matter who wrote it.  This is much faster than syncing many files one by
 * one, but it has to wait for the data of other processes too.
 *
 * Without syncfs() everything is synced on the computer, but sync() may
 * return before the data is on the disk, so this fails with ENOSYS then.
 *
 * Linux only reports write errors here since 5.8. */
gboolean
g_fd_sync_filesystem(int fd)
{
#if SYSLOG_NG_HAVE_DECL_SYNCFS
  return syncfs(fd) == 0;
#else
  sync();
  errno = ENOSYS;
  return FALSE;
#endif
}
