/*
 * Copyright (c) 2002-2011 Balabit
 * Copyright (c) 1998-2011 Balázs Scheidler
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

#ifndef LOGSOURCE_H_INCLUDED
#define LOGSOURCE_H_INCLUDED

#include "logpipe.h"
#include "filterx/filterx-eval.h"
#include "stats/stats-registry.h"
#include "stats/stats-compat.h"
#include "stats/stats-cluster-key-builder.h"
#include "stats/aggregator/stats-aggregator.h"
#include "window-size-counter.h"
#include "dynamic-window.h"

typedef struct _LogSourceOptions
{
  gssize init_window_size;
  const gchar *group_name;
  gboolean keep_timestamp;
  gboolean keep_hostname;
  gboolean chain_hostnames;
  HostResolveOptions host_resolve_options;
  gchar *program_override;
  gint program_override_len;
  gchar *host_override;
  gint host_override_len;
  LogTagId source_group_tag;
  gboolean read_old_records;
  gboolean use_syslogng_pid;
  GArray *tags;
  gint stats_level;
  gint stats_source;
} LogSourceOptions;

typedef struct _LogSource LogSource;

/**
 * LogSource:
 *
 * This structure encapsulates an object which generates messages without
 * defining how those messages are accepted by peers. The most prominent
 * derived class is LogReader which is an extended RFC3164 capable syslog
 * message processor used everywhere.
 **/
struct _LogSource
{
  LogPipe super;
  LogSourceOptions *options;
  gboolean threaded;
  gboolean window_initialized;
  gchar *name;
  gchar *stats_id;
  DynamicWindow dynamic_window;
  gsize initial_window_size;
  gsize wakeup_threshold;
  /* full_window_size = static + dynamic */
  gsize full_window_size;
  gint64 window_full_sleep_nsec;
  AckTrackerFactory *ack_tracker_factory;
  AckTracker *ack_tracker;

  void (*wakeup)(LogSource *s);
  void (*schedule_dynamic_window_realloc)(LogSource *s);

  struct
  {
    /* counters */
    StatsCounterItem *recvd_messages;
    StatsByteCounter recvd_bytes;
    StatsCounterItem *last_message_seen;
    StatsCounterItem *window_available;
    StatsCounterItem *window_capacity;
    StatsCounterItem *window_full_total;
    StatsAggregator *processing_latency;

    /* book-keeping */
    StatsClusterKeyBuilder *stats_kb;
    /* saved for the sources that calculate an aggregated metric from recvd_messages */
    StatsClusterKey *recvd_messages_key;
  } metrics;

  /* the name resolved for the last peer address, reused within the same
   * second to avoid a DNS cache lookup for every message of a connection.  The
   * end of the name is rarely used, so it also keeps the fields above off the
   * cache lines of the flow control state below. */
  struct
  {
    gint64 sec;
    GSockAddr *saddr;
    gsize name_len;
    gchar name[256];
  } resolved_peer;

  /* these are shared between the input/output threads and bouncing back and forth */
  guint32 last_ack_count;
  guint32 ack_count;
  struct timespec last_ack_rate_time;
  atomic_gssize window_size_to_be_reclaimed;
  atomic_gssize pending_reclamation;
  WindowSizeCounter window_size;
};

/* the hot flow control state should not share a cache line with the fields
 * read on every message. This is optimized and checked for 64-bit targets only. */
#if GLIB_SIZEOF_VOID_P == 8
G_STATIC_ASSERT(G_STRUCT_OFFSET(LogSource, last_ack_count) - G_STRUCT_OFFSET(LogSource,
                metrics.window_available) >= 64);
G_STATIC_ASSERT(G_STRUCT_OFFSET(LogSource, last_ack_count) - G_STRUCT_OFFSET(LogSource, ack_tracker) >= 64);
#endif

static inline gboolean
log_source_free_to_send(LogSource *self)
{
  if (window_size_counter_suspended(&self->window_size))
    {
      stats_counter_inc(self->metrics.window_full_total);
      return FALSE;
    }
  return TRUE;
}

static inline gsize
log_source_get_init_window_size(LogSource *self)
{
  return self->initial_window_size;
}

static inline void
log_source_schedule_dynamic_window_realloc(LogSource *s)
{
  if (!s || !s->schedule_dynamic_window_realloc)
    return;
  s->schedule_dynamic_window_realloc(s);
}

gboolean log_source_init(LogPipe *s);
gboolean log_source_deinit(LogPipe *s);

void log_source_post(LogSource *self, LogMessage *msg);
void log_source_post_with_filterx_context(LogSource *self, LogMessage *msg, FilterXEvalContext *filterx_context);
void log_source_drop(LogSource *self, LogMessage *msg);

void log_source_set_options(LogSource *self, LogSourceOptions *options, const gchar *stats_id,
                            StatsClusterKeyBuilder *kb, gboolean threaded, LogExprNode *expr_node);
void log_source_set_ack_tracker_factory(LogSource *self, AckTrackerFactory *factory);
void log_source_set_name(LogSource *self, const gchar *name);
void log_source_mangle_hostname(LogSource *self, LogMessage *msg);
void log_source_init_instance(LogSource *self, GlobalConfig *cfg);
void log_source_options_defaults(LogSourceOptions *options);
void log_source_options_init(LogSourceOptions *options, GlobalConfig *cfg, const gchar *group_name);
void log_source_options_destroy(LogSourceOptions *options);
void log_source_options_set_tags(LogSourceOptions *options, GList *tags);
void log_source_free(LogPipe *s);
void log_source_wakeup(LogSource *self);
void log_source_flow_control_adjust(LogSource *self, guint32 window_size_increment);
void log_source_flow_control_adjust_when_suspended(LogSource *self, guint32 window_size_increment);
void log_source_flow_control_suspend(LogSource *self);
void log_source_ack_batch_begin(void);
void log_source_ack_batch_end(void);
void log_source_release_acked_msg(LogSource *self, AckType ack_type);
void log_source_disable_bookmark_saving(LogSource *self);

void log_source_enable_dynamic_window(LogSource *self, DynamicWindowPool *window_ctr);
void log_source_update_dynamic_window_statistics(LogSource *self);
void log_source_release_available_dynamic_window(LogSource *self);

static inline gboolean
log_source_is_dynamic_window_enabled(LogSource *self)
{
  return dynamic_window_is_enabled(&self->dynamic_window);
}

void log_source_global_init(void);

/* protected */
void log_source_dynamic_window_realloc(LogSource *self);

/* private */
void log_source_destroy_dynamic_window(LogSource *self);
guint32 log_source_gather_dynamic_window_reclamation(LogSource *self, guint32 window_size_increment);

#endif
