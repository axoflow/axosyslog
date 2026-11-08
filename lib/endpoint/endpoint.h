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

#ifndef ENDPOINT_ENDPOINT_H_INCLUDED
#define ENDPOINT_ENDPOINT_H_INCLUDED

#include "syslog-ng.h"
#include "stats/stats-counter.h"

/*
 * LogDestEndpoint: the reachability state of one destination endpoint,
 * identified by its transport and address (e.g. tcp://10.0.0.1:514).
 *
 * Endpoints are shared: every destination driver (or worker) that targets
 * the same transport/address gets the same LogDestEndpoint from the
 * registry (see endpoint-registry.h), reports its connection attempts
 * through a LogDestEndpointReporter, and consults the combined state via
 * log_dest_endpoint_is_reachable().
 *
 * The observed state combines the reports: the endpoint is reachable
 * while any reporter holds an established connection, otherwise it
 * follows the outcome of the most recent attempt.  The admin state is an
 * override on top of that.
 */

typedef enum
{
  LDE_OBSERVED_UNKNOWN,
  LDE_OBSERVED_REACHABLE,
  LDE_OBSERVED_UNREACHABLE,
} LogDestEndpointObservedState;

typedef enum
{
  LDE_ADMIN_AUTO,
  LDE_ADMIN_DISABLED,
  LDE_ADMIN_FORCED_UP,
} LogDestEndpointAdminState;

/* bits of LogDestEndpoint->state */
enum
{
  LDE_STATE_REACHABLE = 0x0001,
  LDE_STATE_FORCED_UP = 0x0002,
};

typedef void (*LogDestEndpointWakeupFunc)(gpointer user_data);

typedef struct _LogDestEndpoint
{
  /* read-only after construction */
  gchar *transport;
  gchar *address;
  gchar *key;

  /* the effective state (LDE_STATE_*), read without locking from any thread */
  gint state;

  /* protected by the registry lock */
  gint ref_cnt;

  /* protected by @lock */
  GMutex lock;
  gint connected_reporters;
  /* also read without locking, see log_dest_endpoint_reporter_connected() */
  LogDestEndpointObservedState last_attempt;
  LogDestEndpointAdminState admin_state;
  gint64 last_change;
  gchar *last_error;
  GList *subscribers;

  /* the destination owning the health check of this endpoint, if any */
  gchar *health_check_owner;
  gchar *health_check_description;
  /* liveness probes decide on their own, recovery probes only recover */
  gboolean health_check_overrides;
  LogDestEndpointObservedState probe_verdict;

  StatsCounterItem *reachable_gauge;
  StatsCounterItem *connection_failures;
} LogDestEndpoint;

/* one connection (driver or worker) reporting into an endpoint */
typedef struct _LogDestEndpointReporter
{
  LogDestEndpoint *endpoint;

  /* identifies the owner (driver or worker) in syslog-ng-ctl, read-only after init */
  gchar *name;

  /* the outcome of this reporter's own last attempt, read without locking */
  gint failed;

  /* protected by endpoint->lock, also read without locking, see
   * log_dest_endpoint_reporter_connected() */
  gboolean connected;
  LogDestEndpointWakeupFunc wakeup;
  gpointer wakeup_user_data;
} LogDestEndpointReporter;

static inline gboolean
log_dest_endpoint_is_reachable(LogDestEndpoint *self)
{
  return !!(g_atomic_int_get(&self->state) & LDE_STATE_REACHABLE);
}

/* Whether the owner of @self should accept new messages for the endpoint,
 * e.g.  instead of rejecting them on a destination-failover path.  Unlike
 * log_dest_endpoint_is_reachable(), this also takes the reporter's own
 * last attempt into account: another driver holding a connection does not
 * help one that cannot connect (e.g. due to a TLS mismatch). */
static inline gboolean
log_dest_endpoint_reporter_is_reachable(LogDestEndpointReporter *self)
{
  gint state = g_atomic_int_get(&self->endpoint->state);

  if (state & LDE_STATE_FORCED_UP)
    return TRUE;
  return (state & LDE_STATE_REACHABLE) && !g_atomic_int_get(&self->failed);
}

static inline const gchar *
log_dest_endpoint_get_key(LogDestEndpoint *self)
{
  return self->key;
}

/* a consistent snapshot of an endpoint, e.g. for syslog-ng-ctl */
typedef struct _LogDestEndpointStatus
{
  gboolean reachable;
  LogDestEndpointObservedState observed_state;
  /* NULL without a health check, see log_dest_endpoint_claim_health_check() */
  gchar *health_check_owner;
  gchar *health_check_description;
  LogDestEndpointObservedState probe_verdict;
  LogDestEndpointAdminState admin_state;
  gint connected_reporters;
  gint64 last_change;
  gchar *last_error;
} LogDestEndpointStatus;

typedef void (*LogDestEndpointReporterFunc)(LogDestEndpointReporter *reporter, gpointer user_data);

const gchar *log_dest_endpoint_observed_state_to_str(LogDestEndpointObservedState state);
const gchar *log_dest_endpoint_admin_state_to_str(LogDestEndpointAdminState state);

void log_dest_endpoint_get_status(LogDestEndpoint *self, LogDestEndpointStatus *status);
void log_dest_endpoint_status_clear(LogDestEndpointStatus *status);
void log_dest_endpoint_foreach_reporter(LogDestEndpoint *self, LogDestEndpointReporterFunc func, gpointer user_data);
void log_dest_endpoint_wake_up_reporters(LogDestEndpoint *self);

LogDestEndpointObservedState log_dest_endpoint_get_observed_state(LogDestEndpoint *self);
LogDestEndpointAdminState log_dest_endpoint_get_admin_state(LogDestEndpoint *self);
void log_dest_endpoint_set_admin_state(LogDestEndpoint *self, LogDestEndpointAdminState admin_state);
gchar *log_dest_endpoint_dup_last_error(LogDestEndpoint *self);
gint64 log_dest_endpoint_get_last_change(LogDestEndpoint *self);

void log_dest_endpoint_reporter_init(LogDestEndpointReporter *self, LogDestEndpoint *endpoint);
void log_dest_endpoint_reporter_set_name(LogDestEndpointReporter *self, const gchar *name);
void log_dest_endpoint_reporter_deinit(LogDestEndpointReporter *self);
void log_dest_endpoint_reporter_connected(LogDestEndpointReporter *self);
void log_dest_endpoint_reporter_failed(LogDestEndpointReporter *self, const gchar *error);
void log_dest_endpoint_reporter_disconnected(LogDestEndpointReporter *self);

/* @wakeup is called whenever the endpoint becomes reachable while this
 * reporter is not connected, so its owner can retry right away instead of
 * waiting for its own reconnect timer.  It is called from whichever thread
 * made the endpoint reachable, with the endpoint locked: it must not call
 * back into the endpoint, posting an iv_event is the expected use. */
void log_dest_endpoint_reporter_subscribe(LogDestEndpointReporter *self, LogDestEndpointWakeupFunc wakeup,
                                          gpointer user_data);
void log_dest_endpoint_reporter_unsubscribe(LogDestEndpointReporter *self);

/* used by health checks, see health-check.h */
gboolean log_dest_endpoint_claim_health_check(LogDestEndpoint *self, const gchar *owner, const gchar *description,
                                              gboolean overrides, gchar **current_owner);
void log_dest_endpoint_unclaim_health_check(LogDestEndpoint *self);
void log_dest_endpoint_report_probe_verdict(LogDestEndpoint *self, gboolean up, const gchar *error);

/* used by the registry */
LogDestEndpoint *log_dest_endpoint_new(const gchar *transport, const gchar *address);
void log_dest_endpoint_free(LogDestEndpoint *self);

#endif
