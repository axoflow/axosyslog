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
#ifndef SYSLOG_NG_COMPAT_VALGRIND_H_INCLUDED
#define SYSLOG_NG_COMPAT_VALGRIND_H_INCLUDED

#include <syslog-ng.h>

#ifdef SYSLOG_NG_HAVE_VALGRIND_CALLGRIND_H
#include <valgrind/callgrind.h>
#endif

/*
 * Run callgrind with --instr-atstart=no and select what gets instrumented
 * with the SYSLOG_NG_VALGRIND_INSTRUMENTATION environment variable.
 */
typedef enum
{
  /* not determined yet, see valgrind_get_instrumentation_mode() */
  VALGRIND_INSTRUMENTATION_UNSET = 0,
  /* default: only while a source posts a message (_log_source_post()), so
   * the profile covers the processing of messages and nothing else */
  VALGRIND_INSTRUMENTATION_MESSAGES,
  /* "running": from the end of startup on, so other threads (e.g.
   * destinations) are measured too; narrow it down with
   * --collect-atstart=no and --toggle-collect */
  VALGRIND_INSTRUMENTATION_RUNNING,
} ValgrindInstrumentationMode;

extern ValgrindInstrumentationMode valgrind_instrumentation_mode;

ValgrindInstrumentationMode valgrind_init_instrumentation_mode(void);

/* parses the environment at the first call, a single load afterwards */
static inline ValgrindInstrumentationMode
valgrind_get_instrumentation_mode(void)
{
  if (G_LIKELY(valgrind_instrumentation_mode != VALGRIND_INSTRUMENTATION_UNSET))
    return valgrind_instrumentation_mode;
  return valgrind_init_instrumentation_mode();
}

static inline void
valgrind_start_instrumentation(void)
{
#ifdef SYSLOG_NG_HAVE_VALGRIND_CALLGRIND_H
  CALLGRIND_START_INSTRUMENTATION;
#endif
}

static inline void
valgrind_stop_instrumentation(void)
{
#ifdef SYSLOG_NG_HAVE_VALGRIND_CALLGRIND_H
  CALLGRIND_STOP_INSTRUMENTATION;
#endif
}

#endif
