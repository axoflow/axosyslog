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

#include "endpoint.h"

static gchar **endpoint_keys;

static GOptionEntry endpoint_key_options[] =
{
  { G_OPTION_REMAINING, 0, 0, G_OPTION_ARG_STRING_ARRAY, &endpoint_keys, NULL, "<transport>://<address>" },
  { NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL }
};

static gint
_dispatch_with_key(const gchar *subcommand, GOptionContext *ctx)
{
  if (!endpoint_keys || !endpoint_keys[0] || endpoint_keys[1])
    {
      gchar *usage = g_option_context_get_help(ctx, TRUE, NULL);
      fprintf(stderr, "Error: exactly one endpoint is expected, as listed by `endpoint list`\n%s\n", usage);
      g_free(usage);
      return 1;
    }

  gchar *command = g_strdup_printf("ENDPOINT %s %s", subcommand, endpoint_keys[0]);
  gint result = dispatch_command(command);
  g_free(command);
  return result;
}

static gint
slng_endpoint_list(int argc, char *argv[], const gchar *mode, GOptionContext *ctx)
{
  return dispatch_command("ENDPOINT LIST");
}

static gint
slng_endpoint_show(int argc, char *argv[], const gchar *mode, GOptionContext *ctx)
{
  return _dispatch_with_key("SHOW", ctx);
}

static gint
slng_endpoint_disable(int argc, char *argv[], const gchar *mode, GOptionContext *ctx)
{
  return _dispatch_with_key("DISABLE", ctx);
}

static gint
slng_endpoint_enable(int argc, char *argv[], const gchar *mode, GOptionContext *ctx)
{
  return _dispatch_with_key("ENABLE", ctx);
}

static gint
slng_endpoint_force_up(int argc, char *argv[], const gchar *mode, GOptionContext *ctx)
{
  return _dispatch_with_key("FORCE_UP", ctx);
}

static gint
slng_endpoint_probe(int argc, char *argv[], const gchar *mode, GOptionContext *ctx)
{
  return _dispatch_with_key("PROBE", ctx);
}

CommandDescriptor endpoint_commands[] =
{
  { "list", no_options, "List the destination endpoints and their reachability", slng_endpoint_list },
  { "show", endpoint_key_options, "Show the details of an endpoint, including the destinations using it", slng_endpoint_show },
  {
    "disable", endpoint_key_options,
    "Treat an endpoint as unreachable: flags(destination-failover) paths fail over to their next alternative",
    slng_endpoint_disable
  },
  { "enable", endpoint_key_options, "Revert disable or force-up: follow the observed reachability again", slng_endpoint_enable },
  { "force-up", endpoint_key_options, "Treat an endpoint as reachable, regardless of connection failures", slng_endpoint_force_up },
  { "probe", endpoint_key_options, "Make the destinations of an endpoint reconnect now, instead of at time-reopen()", slng_endpoint_probe },
  { NULL }
};
