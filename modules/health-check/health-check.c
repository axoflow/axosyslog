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

#include "health-check.h"
#include "mainloop.h"
#include "messages.h"
#include "timeutils/misc.h"

#include <iv.h>
#include <string.h>

#define HEALTH_CHECK_DEFAULT_INTERVAL 5
#define HEALTH_CHECK_DEFAULT_TIMEOUT 2
#define HEALTH_CHECK_DEFAULT_RISE 2
#define HEALTH_CHECK_DEFAULT_FALL 3

/* LogDestEndpointHealthCheckOptions */

void
log_dest_endpoint_health_check_options_defaults(LogDestEndpointHealthCheckOptions *self)
{
  self->probe = NULL;
  self->mode = LDE_HEALTH_CHECK_LIVENESS;
  self->interval = HEALTH_CHECK_DEFAULT_INTERVAL;
  self->timeout = HEALTH_CHECK_DEFAULT_TIMEOUT;
  self->rise = HEALTH_CHECK_DEFAULT_RISE;
  self->fall = HEALTH_CHECK_DEFAULT_FALL;
}

void
log_dest_endpoint_health_check_options_destroy(LogDestEndpointHealthCheckOptions *self)
{
  log_dest_endpoint_probe_options_free(self->probe);
  self->probe = NULL;
}

gboolean
log_dest_endpoint_health_check_options_set_mode(LogDestEndpointHealthCheckOptions *self, const gchar *mode)
{
  if (strcmp(mode, "liveness") == 0)
    self->mode = LDE_HEALTH_CHECK_LIVENESS;
  else if (strcmp(mode, "recovery") == 0)
    self->mode = LDE_HEALTH_CHECK_RECOVERY;
  else
    return FALSE;
  return TRUE;
}

gboolean
log_dest_endpoint_health_check_options_validate(LogDestEndpointHealthCheckOptions *self, GError **error)
{
  if (self->timeout > self->interval)
    {
      g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                  "the timeout() of health-check() must not be longer than its interval()");
      return FALSE;
    }
  return TRUE;
}

/* @probe: the probe in use, which may be the default of the destination */
void
log_dest_endpoint_health_check_options_format(LogDestEndpointHealthCheckOptions *self,
                                              LogDestEndpointProbeOptions *probe, GString *result)
{
  log_dest_endpoint_probe_options_format(probe, result);
  g_string_append_printf(result, " mode(%s) interval(%d) timeout(%d) rise(%d) fall(%d)",
                         self->mode == LDE_HEALTH_CHECK_LIVENESS ? "liveness" : "recovery",
                         self->interval, self->timeout, self->rise, self->fall);
}

/* LogDestEndpointHealthCheck, everything runs in the main thread */

struct _LogDestEndpointHealthCheck
{
  LogDestEndpointHealthCheckOptions options;
  LogDestEndpointProbe *probe;
  LogDestEndpoint *endpoint;
  gchar *owner;

  struct iv_timer interval_timer;
  /* armed while a probe is in flight */
  struct iv_timer timeout_timer;

  gint successes;
  gint failures;
  LogDestEndpointObservedState verdict;
};

static void
_schedule_next_probe(LogDestEndpointHealthCheck *self)
{
  iv_validate_now();
  self->interval_timer.expires = iv_now;
  timespec_add_msec(&self->interval_timer.expires, self->options.interval * 1000L);
  iv_timer_register(&self->interval_timer);
}

static void
_report_verdict(LogDestEndpointHealthCheck *self, gboolean up, const gchar *error)
{
  LogDestEndpointObservedState verdict = up ? LDE_OBSERVED_REACHABLE : LDE_OBSERVED_UNREACHABLE;

  if (verdict == self->verdict)
    return;

  self->verdict = verdict;
  msg_notice(up ? "Destination endpoint health check succeeded" : "Destination endpoint health check failed",
             evt_tag_str("endpoint", log_dest_endpoint_get_key(self->endpoint)),
             evt_tag_str("error", error ? : ""),
             evt_tag_str("driver", self->owner));
  log_dest_endpoint_report_probe_verdict(self->endpoint, up, error);
}

static void
_probe_finished(LogDestEndpointHealthCheck *self, gboolean success, const gchar *error)
{
  msg_debug("Destination endpoint probed",
            evt_tag_str("endpoint", log_dest_endpoint_get_key(self->endpoint)),
            evt_tag_str("result", success ? "success" : "failure"),
            evt_tag_str("error", error ? : ""));

  if (success)
    {
      self->failures = 0;
      if (++self->successes >= self->options.rise)
        _report_verdict(self, TRUE, NULL);
    }
  else
    {
      self->successes = 0;
      if (++self->failures >= self->options.fall)
        _report_verdict(self, FALSE, error);
    }

  _schedule_next_probe(self);
}

static void
_probe_done(gboolean success, const gchar *error, gpointer user_data)
{
  LogDestEndpointHealthCheck *self = (LogDestEndpointHealthCheck *) user_data;

  main_loop_assert_main_thread();
  g_assert(iv_timer_registered(&self->timeout_timer));

  iv_timer_unregister(&self->timeout_timer);
  _probe_finished(self, success, error);
}

static void
_probe_timed_out(gpointer s)
{
  LogDestEndpointHealthCheck *self = (LogDestEndpointHealthCheck *) s;

  log_dest_endpoint_probe_cancel(self->probe);
  _probe_finished(self, FALSE, "timeout");
}

static void
_run_probe(LogDestEndpointHealthCheck *self)
{
  if (self->options.mode == LDE_HEALTH_CHECK_RECOVERY)
    {
      /* a recovery probe has nothing to do while the destinations get through */
      if (log_dest_endpoint_is_reachable(self->endpoint))
        {
          self->successes = self->failures = 0;
          self->verdict = LDE_OBSERVED_UNKNOWN;
          _schedule_next_probe(self);
          return;
        }

      /* the endpoint relapsed since we found it up (e.g. the destinations
       * failed again right away): recover it again, once rise() probes succeed */
      if (self->verdict == LDE_OBSERVED_REACHABLE)
        {
          self->successes = self->failures = 0;
          self->verdict = LDE_OBSERVED_UNKNOWN;
        }
    }

  iv_validate_now();
  self->timeout_timer.expires = iv_now;
  timespec_add_msec(&self->timeout_timer.expires, self->options.timeout * 1000L);
  iv_timer_register(&self->timeout_timer);

  /* NOTE: the probe may finish right away */
  log_dest_endpoint_probe_start(self->probe, self->options.timeout, _probe_done, self);
}

static void
_interval_elapsed(gpointer s)
{
  _run_probe((LogDestEndpointHealthCheck *) s);
}

static void
_free(LogDestEndpointHealthCheck *self)
{
  log_dest_endpoint_probe_free(self->probe);
  g_free(self->owner);
  g_free(self);
}

/* fails if another destination already health checks the endpoint of
 * @probe, which is a configuration error */
LogDestEndpointHealthCheck *
log_dest_endpoint_health_check_start(LogDestEndpointHealthCheckOptions *options,
                                     LogDestEndpointProbeOptions *probe_options,
                                     LogDestEndpointProbe *probe, const gchar *owner)
{
  main_loop_assert_main_thread();

  LogDestEndpointHealthCheck *self = g_new0(LogDestEndpointHealthCheck, 1);
  self->options = *options;
  self->options.probe = NULL;
  self->probe = probe;
  self->endpoint = probe->endpoint;
  self->owner = g_strdup(owner);
  self->verdict = LDE_OBSERVED_UNKNOWN;

  IV_TIMER_INIT(&self->interval_timer);
  self->interval_timer.cookie = self;
  self->interval_timer.handler = _interval_elapsed;
  IV_TIMER_INIT(&self->timeout_timer);
  self->timeout_timer.cookie = self;
  self->timeout_timer.handler = _probe_timed_out;

  GString *description = g_string_new("");
  log_dest_endpoint_health_check_options_format(&self->options, probe_options, description);

  gchar *current_owner = NULL;
  gboolean claimed = log_dest_endpoint_claim_health_check(self->endpoint, owner, description->str,
                                                          self->options.mode == LDE_HEALTH_CHECK_LIVENESS,
                                                          &current_owner);
  g_string_free(description, TRUE);

  if (!claimed)
    {
      msg_error("Error initializing health-check(): the endpoint already has a health check, "
                "configure it only in one of the destinations sending to it",
                evt_tag_str("endpoint", log_dest_endpoint_get_key(self->endpoint)),
                evt_tag_str("driver", owner),
                evt_tag_str("health_checked_by", current_owner));
      g_free(current_owner);
      _free(self);
      return NULL;
    }

  /* probe right away */
  iv_validate_now();
  self->interval_timer.expires = iv_now;
  iv_timer_register(&self->interval_timer);
  return self;
}

void
log_dest_endpoint_health_check_stop(LogDestEndpointHealthCheck *self)
{
  if (!self)
    return;

  main_loop_assert_main_thread();

  if (iv_timer_registered(&self->timeout_timer))
    {
      iv_timer_unregister(&self->timeout_timer);
      log_dest_endpoint_probe_cancel(self->probe);
    }
  if (iv_timer_registered(&self->interval_timer))
    iv_timer_unregister(&self->interval_timer);
  log_dest_endpoint_unclaim_health_check(self->endpoint);
  _free(self);
}
