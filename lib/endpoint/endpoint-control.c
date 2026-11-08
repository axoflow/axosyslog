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

#include "endpoint/endpoint-control.h"
#include "endpoint/endpoint-registry.h"
#include "control/control-connection.h"
#include "control/control-commands.h"
#include "messages.h"
#include "mainloop.h"
#include "cfg.h"

#include <string.h>

/*
 * ENDPOINT LIST
 * ENDPOINT SHOW <key>
 * ENDPOINT DISABLE|ENABLE|FORCE_UP <key>
 * ENDPOINT PROBE <key>
 *
 * where <key> is "<transport>://<address>", as listed by ENDPOINT LIST.
 * Admin overrides (DISABLE, FORCE_UP) are kept in the persist file, so they
 * survive restarts, too.
 */

static void
_format_time(GString *result, gint64 usec)
{
  GDateTime *dt = g_date_time_new_from_unix_utc(usec / G_USEC_PER_SEC);
  gchar *formatted = g_date_time_format(dt, "%Y-%m-%dT%H:%M:%SZ");

  g_string_append(result, formatted);
  g_free(formatted);
  g_date_time_unref(dt);
}

static void
_format_endpoint_line(LogDestEndpoint *endpoint, gpointer user_data)
{
  GString *result = (GString *) user_data;
  LogDestEndpointStatus status;

  log_dest_endpoint_get_status(endpoint, &status);
  g_string_append_printf(result, "endpoint=%s state=%s observed=%s admin=%s connections=%d last-change=",
                         log_dest_endpoint_get_key(endpoint),
                         status.reachable ? "reachable" : "unreachable",
                         log_dest_endpoint_observed_state_to_str(status.observed_state),
                         log_dest_endpoint_admin_state_to_str(status.admin_state),
                         status.connected_reporters);
  _format_time(result, status.last_change);
  if (status.health_check_owner)
    g_string_append_printf(result, " health-check=%s", log_dest_endpoint_observed_state_to_str(status.probe_verdict));
  if (status.last_error)
    g_string_append_printf(result, " last-error=%s", status.last_error);
  g_string_append_c(result, '\n');
  log_dest_endpoint_status_clear(&status);
}

static void
_format_reporter(LogDestEndpointReporter *reporter, gpointer user_data)
{
  GString *result = (GString *) user_data;
  const gchar *state = reporter->connected ? "connected" : (g_atomic_int_get(&reporter->failed) ? "failed" : "idle");

  g_string_append_printf(result, "  %s %s\n", reporter->name ? : "(unnamed)", state);
}

static void
_show(LogDestEndpoint *endpoint, GString *result)
{
  LogDestEndpointStatus status;

  log_dest_endpoint_get_status(endpoint, &status);
  g_string_append_printf(result,
                         "OK endpoint: %s\n"
                         "state: %s\n"
                         "observed: %s\n"
                         "admin: %s\n"
                         "connections: %d\n"
                         "last-change: ",
                         log_dest_endpoint_get_key(endpoint),
                         status.reachable ? "reachable" : "unreachable",
                         log_dest_endpoint_observed_state_to_str(status.observed_state),
                         log_dest_endpoint_admin_state_to_str(status.admin_state),
                         status.connected_reporters);
  _format_time(result, status.last_change);
  g_string_append_printf(result, "\nlast-error: %s\n", status.last_error ? : "");
  if (status.health_check_owner)
    g_string_append_printf(result, "health-check: %s, configured in %s, verdict: %s\n",
                           status.health_check_description, status.health_check_owner,
                           log_dest_endpoint_observed_state_to_str(status.probe_verdict));
  else
    g_string_append(result, "health-check: none\n");
  g_string_append(result, "destinations:\n");
  log_dest_endpoint_foreach_reporter(endpoint, _format_reporter, result);
  log_dest_endpoint_status_clear(&status);
}

static void
_set_admin_state(LogDestEndpoint *endpoint, LogDestEndpointAdminState admin_state, GString *result)
{
  log_dest_endpoint_set_admin_state(endpoint, admin_state);

  GlobalConfig *cfg = main_loop_get_current_config(main_loop_get_instance());
  if (cfg && cfg->state)
    log_dest_endpoint_registry_save_admin_state(cfg->state, endpoint);

  msg_notice("Destination endpoint admin state changed",
             evt_tag_str("endpoint", log_dest_endpoint_get_key(endpoint)),
             evt_tag_str("admin", log_dest_endpoint_admin_state_to_str(admin_state)));
  g_string_printf(result, "OK Endpoint %s is now %s\n", log_dest_endpoint_get_key(endpoint),
                  log_dest_endpoint_admin_state_to_str(admin_state));
}

static void
_probe(LogDestEndpoint *endpoint, GString *result)
{
  log_dest_endpoint_wake_up_reporters(endpoint);
  g_string_printf(result, "OK Destinations of endpoint %s are reconnecting\n", log_dest_endpoint_get_key(endpoint));
}

static gboolean
_process_endpoint_subcommand(const gchar *subcommand, LogDestEndpoint *endpoint, GString *result)
{
  if (strcmp(subcommand, "SHOW") == 0)
    _show(endpoint, result);
  else if (strcmp(subcommand, "DISABLE") == 0)
    _set_admin_state(endpoint, LDE_ADMIN_DISABLED, result);
  else if (strcmp(subcommand, "ENABLE") == 0)
    _set_admin_state(endpoint, LDE_ADMIN_AUTO, result);
  else if (strcmp(subcommand, "FORCE_UP") == 0)
    _set_admin_state(endpoint, LDE_ADMIN_FORCED_UP, result);
  else if (strcmp(subcommand, "PROBE") == 0)
    _probe(endpoint, result);
  else
    return FALSE;
  return TRUE;
}

static void
_control_endpoint(ControlConnection *cc, GString *command, gpointer user_data, gboolean *cancelled)
{
  gchar **arguments = g_strsplit(command->str, " ", 3);
  GString *result = g_string_new(NULL);
  const gchar *subcommand = arguments[1];
  const gchar *key = subcommand ? arguments[2] : NULL;

  if (!subcommand)
    {
      g_string_assign(result, "FAIL Missing subcommand\n");
    }
  else if (strcmp(subcommand, "LIST") == 0)
    {
      g_string_assign(result, "OK ");
      log_dest_endpoint_registry_foreach(_format_endpoint_line, result);
    }
  else if (!key || !key[0])
    {
      g_string_printf(result, "FAIL Missing endpoint argument to %s\n", subcommand);
    }
  else
    {
      LogDestEndpoint *endpoint = log_dest_endpoint_registry_lookup(key);

      if (!endpoint)
        g_string_printf(result, "FAIL Unknown endpoint: %s\n", key);
      else if (!_process_endpoint_subcommand(subcommand, endpoint, result))
        g_string_printf(result, "FAIL Invalid subcommand: %s\n", subcommand);

      log_dest_endpoint_registry_release(endpoint);
    }

  g_strfreev(arguments);
  control_connection_send_reply(cc, result);
}

void
log_dest_endpoint_register_control_commands(void)
{
  control_register_command("ENDPOINT", _control_endpoint, NULL, FALSE);
}
