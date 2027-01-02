/*
 * Copyright (c) 2018 Balabit
 * Copyright (c) 2010 Balázs Scheidler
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

#include "userdb.h"

#include <grp.h>

Test(user_db, resolve_user_root)
{
  gint uid;

  /* On OSX the root user is disabled by default */
#ifndef __APPLE__
  cr_assert(resolve_user("root", &uid));
  cr_assert(eq(int, uid, 0));
#endif
  cr_assert(resolve_user("0", &uid));
  cr_assert(eq(int, uid, 0));
}

Test(user_db, resolve_non_existing_user)
{
  gint uid;

  cr_assert(not(resolve_user("nemtudom", &uid)));
  cr_assert(not(resolve_user("", &uid)));
}

Test(user_db, resolve_primary_group)
{
  gchar *name = NULL;
  gint gid = -1;

  cr_assert(resolve_primary_group("root", 0, &name, &gid));
  cr_assert(eq(str, name, "root"));
  cr_assert(eq(int, gid, 0));
  g_free(name);

  name = NULL;
  gid = -1;
  cr_assert(resolve_primary_group("0", 0, &name, &gid));
  cr_assert(eq(str, name, "root"));
  cr_assert(eq(int, gid, 0));
  g_free(name);
}

Test(user_db, resolve_primary_group_of_non_existing_user)
{
  gchar *name = NULL;
  gint gid = -1;

  cr_assert(not(resolve_primary_group("nemtudom", 1999999999, &name, &gid)));
  cr_assert_null(name);
  cr_assert(eq(int, gid, -1));
}

Test(user_db, resolve_group)
{
  gint gid;

  cr_assert(resolve_group("0", &gid));
  cr_assert(eq(int, gid, 0));

  cr_assert(resolve_group("sys", &gid));

  cr_assert(resolve_group("-1", &gid));
  cr_assert(eq(int, gid, -1));
}

Test(user_db, resolve_non_existing_group)
{
  gint gid;

  cr_assert(not(resolve_group("nincsily", &gid)));
  cr_assert(not(resolve_group("", &gid)));
}

/* On OSX the root user is disabled by default */
#ifndef __APPLE__
Test(user_db, resolve_user_group)
{
  gint uid;
  gint gid;
  char str[] = "root:sys";

  struct group *sys_group = getgrnam("sys");
  cr_assert(not(zero(ptr, sys_group)));

  gint expected_gid = sys_group->gr_gid;

  cr_assert(resolve_user_group(str, &uid, &gid));
  cr_assert(eq(int, uid, 0));
  cr_assert(eq(int, gid, expected_gid));
}
#endif

Test(user_db, resolve_none_existing_user_group)
{
  gint uid;
  gint gid;
  char str[] = "nemtudom:nincsily";

  cr_assert(not(resolve_user_group(str, &uid, &gid)));
}
