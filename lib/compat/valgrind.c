/*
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

#include "compat/valgrind.h"

#include <stdlib.h>
#include <string.h>

ValgrindInstrumentationMode valgrind_instrumentation_mode = VALGRIND_INSTRUMENTATION_UNSET;

/* slow path of valgrind_get_instrumentation_mode(); competing first calls
 * parse the environment twice and store the same value */
ValgrindInstrumentationMode
valgrind_init_instrumentation_mode(void)
{
  const gchar *env = getenv("SYSLOG_NG_VALGRIND_INSTRUMENTATION");
  ValgrindInstrumentationMode mode = VALGRIND_INSTRUMENTATION_MESSAGES;

  if (env && strcmp(env, "running") == 0)
    mode = VALGRIND_INSTRUMENTATION_RUNNING;

  valgrind_instrumentation_mode = mode;
  return mode;
}
