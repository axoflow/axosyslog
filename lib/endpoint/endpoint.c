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

#include "endpoint/endpoint.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"
#include "metrics/metric-names.h"
#include "messages.h"

static LogDestEndpointObservedState
_observed_state(LogDestEndpoint *self)
{
  /* a liveness probe overrides what the destinations observe, once it has a verdict */
  if (self->health_check_overrides && self->probe_verdict != LDE_OBSERVED_UNKNOWN)
    return self->probe_verdict;

  if (self->connected_reporters > 0)
    return LDE_OBSERVED_REACHABLE;
  return self->last_attempt;
}

static gint
_effective_state(LogDestEndpoint *self)
{
  switch (self->admin_state)
    {
    case LDE_ADMIN_DISABLED:
      return 0;
    case LDE_ADMIN_FORCED_UP:
      return LDE_STATE_REACHABLE | LDE_STATE_FORCED_UP;
    case LDE_ADMIN_AUTO:
    default:
      /* an endpoint nobody tried yet is assumed to be reachable */
      return _observed_state(self) != LDE_OBSERVED_UNREACHABLE ? LDE_STATE_REACHABLE : 0;
    }
}

/* NOTE: runs with self->lock held */
static void
_wake_up_subscribers(LogDestEndpoint *self)
{
  for (GList *l = self->subscribers; l; l = l->next)
    {
      LogDestEndpointReporter *reporter = l->data;

      if (!reporter->connected)
        reporter->wakeup(reporter->wakeup_user_data);
    }
}

/* NOTE: runs with self->lock held */
static void
_update_reachability(LogDestEndpoint *self)
{
  gint old_state = g_atomic_int_get(&self->state);
  gint new_state = _effective_state(self);

  if (new_state == old_state)
    return;

  g_atomic_int_set(&self->state, new_state);

  gboolean reachable = !!(new_state & LDE_STATE_REACHABLE);
  if (reachable == !!(old_state & LDE_STATE_REACHABLE))
    return;

  self->last_change = g_get_real_time();
  stats_counter_set(self->reachable_gauge, reachable);

  msg_debug(reachable ? "Destination endpoint became reachable" : "Destination endpoint became unreachable",
            evt_tag_str("endpoint", self->key));

  if (reachable)
    _wake_up_subscribers(self);
}

const gchar *
log_dest_endpoint_observed_state_to_str(LogDestEndpointObservedState state)
{
  switch (state)
    {
    case LDE_OBSERVED_REACHABLE:
      return "reachable";
    case LDE_OBSERVED_UNREACHABLE:
      return "unreachable";
    case LDE_OBSERVED_UNKNOWN:
    default:
      return "unknown";
    }
}

const gchar *
log_dest_endpoint_admin_state_to_str(LogDestEndpointAdminState state)
{
  switch (state)
    {
    case LDE_ADMIN_DISABLED:
      return "disabled";
    case LDE_ADMIN_FORCED_UP:
      return "forced-up";
    case LDE_ADMIN_AUTO:
    default:
      return "auto";
    }
}

void
log_dest_endpoint_get_status(LogDestEndpoint *self, LogDestEndpointStatus *status)
{
  g_mutex_lock(&self->lock);
  status->reachable = log_dest_endpoint_is_reachable(self);
  status->observed_state = _observed_state(self);
  status->admin_state = self->admin_state;
  status->connected_reporters = self->connected_reporters;
  status->last_change = self->last_change;
  status->last_error = g_strdup(self->last_error);
  status->health_check_owner = g_strdup(self->health_check_owner);
  status->health_check_description = g_strdup(self->health_check_description);
  status->probe_verdict = self->probe_verdict;
  g_mutex_unlock(&self->lock);
}

void
log_dest_endpoint_status_clear(LogDestEndpointStatus *status)
{
  g_free(status->last_error);
  status->last_error = NULL;
  g_free(status->health_check_owner);
  status->health_check_owner = NULL;
  g_free(status->health_check_description);
  status->health_check_description = NULL;
}

/* only one destination may health check an endpoint, a second one is a
 * configuration error: returns FALSE with the name of the current owner in
 * @current_owner (to be freed by the caller) */
gboolean
log_dest_endpoint_claim_health_check(LogDestEndpoint *self, const gchar *owner, const gchar *description,
                                     gboolean overrides, gchar **current_owner)
{
  g_mutex_lock(&self->lock);
  if (self->health_check_owner)
    {
      *current_owner = g_strdup(self->health_check_owner);
      g_mutex_unlock(&self->lock);
      return FALSE;
    }

  self->health_check_owner = g_strdup(owner);
  self->health_check_description = g_strdup(description);
  self->health_check_overrides = overrides;
  self->probe_verdict = LDE_OBSERVED_UNKNOWN;
  g_mutex_unlock(&self->lock);
  return TRUE;
}

void
log_dest_endpoint_unclaim_health_check(LogDestEndpoint *self)
{
  g_mutex_lock(&self->lock);
  g_free(self->health_check_owner);
  self->health_check_owner = NULL;
  g_free(self->health_check_description);
  self->health_check_description = NULL;
  self->health_check_overrides = FALSE;
  self->probe_verdict = LDE_OBSERVED_UNKNOWN;
  _update_reachability(self);
  g_mutex_unlock(&self->lock);
}

/* the health check changed its mind (after rise() successes or fall() failures) */
void
log_dest_endpoint_report_probe_verdict(LogDestEndpoint *self, gboolean up, const gchar *error)
{
  g_mutex_lock(&self->lock);
  self->probe_verdict = up ? LDE_OBSERVED_REACHABLE : LDE_OBSERVED_UNREACHABLE;

  /* a recovery probe does not mark the endpoint down, but finding it up
   * counts as a successful attempt, waking up the destinations */
  if (!self->health_check_overrides && up)
    g_atomic_int_set(&self->last_attempt, LDE_OBSERVED_REACHABLE);

  if (!up && error)
    {
      g_free(self->last_error);
      self->last_error = g_strdup_printf("health-check: %s", error);
    }
  _update_reachability(self);
  g_mutex_unlock(&self->lock);
}

/* @func runs with the endpoint locked, see log_dest_endpoint_reporter_subscribe() */
void
log_dest_endpoint_foreach_reporter(LogDestEndpoint *self, LogDestEndpointReporterFunc func, gpointer user_data)
{
  g_mutex_lock(&self->lock);
  for (GList *l = self->subscribers; l; l = l->next)
    func((LogDestEndpointReporter *) l->data, user_data);
  g_mutex_unlock(&self->lock);
}

/* e.g. after the server was fixed: retry now instead of at time-reopen() */
void
log_dest_endpoint_wake_up_reporters(LogDestEndpoint *self)
{
  g_mutex_lock(&self->lock);
  _wake_up_subscribers(self);
  g_mutex_unlock(&self->lock);
}

LogDestEndpointObservedState
log_dest_endpoint_get_observed_state(LogDestEndpoint *self)
{
  g_mutex_lock(&self->lock);
  LogDestEndpointObservedState state = _observed_state(self);
  g_mutex_unlock(&self->lock);
  return state;
}

LogDestEndpointAdminState
log_dest_endpoint_get_admin_state(LogDestEndpoint *self)
{
  g_mutex_lock(&self->lock);
  LogDestEndpointAdminState admin_state = self->admin_state;
  g_mutex_unlock(&self->lock);
  return admin_state;
}

void
log_dest_endpoint_set_admin_state(LogDestEndpoint *self, LogDestEndpointAdminState admin_state)
{
  g_mutex_lock(&self->lock);
  self->admin_state = admin_state;
  _update_reachability(self);
  g_mutex_unlock(&self->lock);
}

gchar *
log_dest_endpoint_dup_last_error(LogDestEndpoint *self)
{
  g_mutex_lock(&self->lock);
  gchar *last_error = g_strdup(self->last_error);
  g_mutex_unlock(&self->lock);
  return last_error;
}

gint64
log_dest_endpoint_get_last_change(LogDestEndpoint *self)
{
  g_mutex_lock(&self->lock);
  gint64 last_change = self->last_change;
  g_mutex_unlock(&self->lock);
  return last_change;
}

/* LogDestEndpointReporter */

/* NOTE: runs with endpoint->lock held */
static void
_reporter_drop_connection(LogDestEndpointReporter *self)
{
  if (!self->connected)
    return;

  g_atomic_int_set(&self->connected, FALSE);
  self->endpoint->connected_reporters--;
}

void
log_dest_endpoint_reporter_connected(LogDestEndpointReporter *self)
{
  LogDestEndpoint *endpoint = self->endpoint;

  /* nothing would change: callers may report every delivery without locking */
  if (g_atomic_int_get(&self->connected) &&
      g_atomic_int_get(&endpoint->last_attempt) == LDE_OBSERVED_REACHABLE)
    return;

  g_mutex_lock(&endpoint->lock);
  if (!self->connected)
    {
      g_atomic_int_set(&self->connected, TRUE);
      endpoint->connected_reporters++;
    }
  g_atomic_int_set(&self->failed, FALSE);
  g_atomic_int_set(&endpoint->last_attempt, LDE_OBSERVED_REACHABLE);
  _update_reachability(endpoint);
  g_mutex_unlock(&endpoint->lock);
}

/* a connection attempt failed, or an established connection was lost
 * due to an error */
void
log_dest_endpoint_reporter_failed(LogDestEndpointReporter *self, const gchar *error)
{
  LogDestEndpoint *endpoint = self->endpoint;

  g_mutex_lock(&endpoint->lock);
  _reporter_drop_connection(self);
  g_atomic_int_set(&self->failed, TRUE);
  g_atomic_int_set(&endpoint->last_attempt, LDE_OBSERVED_UNREACHABLE);
  g_free(endpoint->last_error);
  endpoint->last_error = g_strdup(error);
  stats_counter_inc(endpoint->connection_failures);
  _update_reachability(endpoint);
  g_mutex_unlock(&endpoint->lock);
}

/* an established connection was closed without an error, e.g. at deinit */
void
log_dest_endpoint_reporter_disconnected(LogDestEndpointReporter *self)
{
  LogDestEndpoint *endpoint = self->endpoint;

  g_mutex_lock(&endpoint->lock);
  _reporter_drop_connection(self);
  _update_reachability(endpoint);
  g_mutex_unlock(&endpoint->lock);
}

void
log_dest_endpoint_reporter_subscribe(LogDestEndpointReporter *self, LogDestEndpointWakeupFunc wakeup,
                                     gpointer user_data)
{
  LogDestEndpoint *endpoint = self->endpoint;

  g_mutex_lock(&endpoint->lock);
  g_assert(!self->wakeup);
  self->wakeup = wakeup;
  self->wakeup_user_data = user_data;
  endpoint->subscribers = g_list_prepend(endpoint->subscribers, self);
  g_mutex_unlock(&endpoint->lock);
}

/* once this returns, @self's wakeup callback is not running and will not be called */
void
log_dest_endpoint_reporter_unsubscribe(LogDestEndpointReporter *self)
{
  LogDestEndpoint *endpoint = self->endpoint;

  g_mutex_lock(&endpoint->lock);
  if (self->wakeup)
    {
      endpoint->subscribers = g_list_remove(endpoint->subscribers, self);
      self->wakeup = NULL;
      self->wakeup_user_data = NULL;
    }
  g_mutex_unlock(&endpoint->lock);
}

/* must be called before subscribing */
void
log_dest_endpoint_reporter_set_name(LogDestEndpointReporter *self, const gchar *name)
{
  g_assert(!self->wakeup);
  g_free(self->name);
  self->name = g_strdup(name);
}

void
log_dest_endpoint_reporter_init(LogDestEndpointReporter *self, LogDestEndpoint *endpoint)
{
  self->endpoint = endpoint;
  self->name = NULL;
  self->failed = FALSE;
  self->connected = FALSE;
  self->wakeup = NULL;
  self->wakeup_user_data = NULL;
}

void
log_dest_endpoint_reporter_deinit(LogDestEndpointReporter *self)
{
  if (!self->endpoint)
    return;

  log_dest_endpoint_reporter_unsubscribe(self);
  log_dest_endpoint_reporter_disconnected(self);
  self->endpoint = NULL;
  g_free(self->name);
  self->name = NULL;
}

/* LogDestEndpoint */

static void
_init_stats_key(LogDestEndpoint *self, StatsClusterKey *sc_key, const gchar *name, StatsClusterLabel *labels)
{
  labels[0] = stats_cluster_label("transport", self->transport);
  labels[1] = stats_cluster_label("address", self->address);
  stats_cluster_single_key_set(sc_key, name, labels, 2);
}

static void
_register_counters(LogDestEndpoint *self)
{
  StatsClusterLabel labels[2];
  StatsClusterKey sc_key;

  stats_lock();
  _init_stats_key(self, &sc_key, METRIC(endpoint_reachable), labels);
  stats_register_counter(STATS_LEVEL0, &sc_key, SC_TYPE_SINGLE_VALUE, &self->reachable_gauge);
  _init_stats_key(self, &sc_key, METRIC(endpoint_connection_failures_total), labels);
  stats_register_counter(STATS_LEVEL0, &sc_key, SC_TYPE_SINGLE_VALUE, &self->connection_failures);
  stats_unlock();

  stats_counter_set(self->reachable_gauge, log_dest_endpoint_is_reachable(self));
}

static void
_unregister_counters(LogDestEndpoint *self)
{
  StatsClusterLabel labels[2];
  StatsClusterKey sc_key;

  stats_lock();
  _init_stats_key(self, &sc_key, METRIC(endpoint_reachable), labels);
  stats_unregister_counter(&sc_key, SC_TYPE_SINGLE_VALUE, &self->reachable_gauge);
  _init_stats_key(self, &sc_key, METRIC(endpoint_connection_failures_total), labels);
  stats_unregister_counter(&sc_key, SC_TYPE_SINGLE_VALUE, &self->connection_failures);
  stats_unlock();
}

/* @transport and @address are expected in their normalized form, see
 * log_dest_endpoint_registry_acquire() */
LogDestEndpoint *
log_dest_endpoint_new(const gchar *transport, const gchar *address)
{
  LogDestEndpoint *self = g_new0(LogDestEndpoint, 1);

  self->transport = g_strdup(transport);
  self->address = g_strdup(address);
  self->key = g_strdup_printf("%s://%s", transport, address);
  self->state = LDE_STATE_REACHABLE;
  self->last_attempt = LDE_OBSERVED_UNKNOWN;
  self->admin_state = LDE_ADMIN_AUTO;
  self->last_change = g_get_real_time();
  g_mutex_init(&self->lock);

  _register_counters(self);
  return self;
}

void
log_dest_endpoint_free(LogDestEndpoint *self)
{
  g_assert(!self->subscribers);
  g_assert(!self->health_check_owner);
  _unregister_counters(self);
  g_mutex_clear(&self->lock);
  g_free(self->last_error);
  g_free(self->key);
  g_free(self->address);
  g_free(self->transport);
  g_free(self);
}
