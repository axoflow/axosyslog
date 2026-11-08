/*
 * Copyright (c) 2016 Marc Falzon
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

#include "http-parser.h"
#include "plugin.h"
#include "plugin-types.h"

extern CfgParser http_source_parser;
extern CfgParser elasticsearch_bulk_parser;

static Plugin http_plugins[] =
{
  {
    .type = LL_CONTEXT_DESTINATION,
    .name = "http",
    .parser = &http_parser,
  },
  {
    .type = LL_CONTEXT_HEALTH_CHECK_PROBE,
    .name = "http-request",
    .parser = &http_request_probe_parser,
  },
  {
    .type = LL_CONTEXT_SOURCE,
    .name = "ehttp",
    .parser = &http_source_parser,
  },
  {
    .type = LL_CONTEXT_SOURCE,
    .name = "elasticsearch-bulk",
    .parser = &elasticsearch_bulk_parser,
  },
};

gboolean
http_module_init(PluginContext *context, CfgArgs *args)
{
  plugin_register(context, http_plugins, G_N_ELEMENTS(http_plugins));
  return TRUE;
}

const ModuleInfo http_module_info =
{
  .canonical_name = "http",
  .version = SYSLOG_NG_VERSION,
  .description = "The http module provides HTTP destination support for syslog-ng.",
  .core_revision = SYSLOG_NG_SOURCE_REVISION,
  .plugins = http_plugins,
  .plugins_len = G_N_ELEMENTS(http_plugins),
};
