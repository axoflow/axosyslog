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

#include "cfg-parser.h"

#include "health-check-driver-plugin.h"
#include "health-check-grammar.h"

extern int health_check_debug;

int health_check_parse(CfgLexer *lexer, gpointer *instance, gpointer arg);

/* NOTE: probe names are not keywords here, so that they are looked up as
 * plugins of the health-check-probe context */
static CfgLexerKeyword health_check_keywords[] =
{
  { "health_check",       KW_HEALTH_CHECK },
  { "interval",           KW_INTERVAL },
  { "rise",               KW_RISE },
  { "fall",               KW_FALL },
  { NULL }
};

CfgParser health_check_parser =
{
#if SYSLOG_NG_ENABLE_DEBUG
  .debug_flag = &health_check_debug,
#endif
  .name = "health_check",
  .keywords = health_check_keywords,
  .parse = (gint (*)(CfgLexer *, gpointer *, gpointer)) health_check_parse,
  .cleanup = (void (*)(gpointer)) log_driver_plugin_free,
};

static CfgLexerKeyword health_check_probe_keywords[] =
{
  { "tcp_connect",        KW_TCP_CONNECT },
  { NULL }
};

CfgParser health_check_probe_parser =
{
#if SYSLOG_NG_ENABLE_DEBUG
  .debug_flag = &health_check_debug,
#endif
  .name = "health_check_probe",
  .keywords = health_check_probe_keywords,
  .parse = (gint (*)(CfgLexer *, gpointer *, gpointer)) health_check_parse,
  .cleanup = (void (*)(gpointer)) log_dest_endpoint_probe_options_free,
};

CFG_PARSER_IMPLEMENT_LEXER_BINDING(health_check_, HEALTH_CHECK_, gpointer *)
