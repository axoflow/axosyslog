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
#include "plugin.h"
#include "plugin-types.h"

#include "health-check-parser.h"

static Plugin health_check_plugins[] =
{
  {
    .type = LL_CONTEXT_INNER_DEST,
    .name = "health-check",
    .parser = &health_check_parser,
  },
  {
    .type = LL_CONTEXT_HEALTH_CHECK_PROBE,
    .name = "tcp-connect",
    .parser = &health_check_probe_parser,
  },
};

gboolean
health_check_module_init(PluginContext *context, CfgArgs *args)
{
  plugin_register(context, health_check_plugins, G_N_ELEMENTS(health_check_plugins));
  return TRUE;
}

const ModuleInfo health_check_module_info =
{
  .canonical_name = "health_check",
  .version = SYSLOG_NG_VERSION,
  .description = "Health checks probing the endpoints of destinations",
  .core_revision = SYSLOG_NG_SOURCE_REVISION,
  .plugins = health_check_plugins,
  .plugins_len = G_N_ELEMENTS(health_check_plugins),
};
