/*
 * Copyright (c) 2002-2012 Balabit
 * Copyright (c) 1998-2012 Balázs Scheidler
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

#include "logsource.h"
#include "filterx/filterx-eval.h"
#include "messages.h"
#include "host-resolve.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-logpipe.h"
#include "stats/stats-cluster-single.h"
#include "stats/stats-counter-batch.h"
#include "stats/aggregator/stats-aggregator-registry.h"
#include "msg-stats.h"
#include "ack-tracker/ack_tracker.h"
#include "ack-tracker/ack_tracker_factory.h"
#include "timeutils/misc.h"
#include "timeutils/unixtime.h"
#include "compat/time.h"
#include "compat/pow2.h"
#include "scratch-buffers.h"
#include "mainloop.h"
#include "mainloop-call.h"
#include "compat/valgrind.h"
#include "tls-support.h"

#include <string.h>
#include <unistd.h>

gboolean accurate_nanosleep = FALSE;

/* Batch source wakeups: only re-arm the source once this many slots have
 * been freed up in the flow-control window since it ran out.  Amortizes
 * wakeup overhead under high message rates.  Clamped to the source's
 * initial_window_size at use, so small windows still get woken. */
#define LOG_SOURCE_WAKEUP_BATCH_SIZE 100

void
log_source_wakeup(LogSource *self)
{
  if (self->wakeup)
    self->wakeup(self);

  msg_diagnostics("Source has been resumed", log_pipe_location_tag(&self->super));
}

static inline gsize
_window_size_add(LogSource *self, gsize value, gboolean *suspended)
{
  stats_counter_add(self->metrics.window_available, value);
  return window_size_counter_add(&self->window_size, value, suspended);
}

static inline gsize
_window_size_sub(LogSource *self, gsize value, gboolean *suspended)
{
  stats_counter_sub(self->metrics.window_available, value);
  return window_size_counter_sub(&self->window_size, value, suspended);
}

static inline void
_flow_control_window_size_adjust(LogSource *self, guint32 window_size_increment, gboolean last_ack_type_is_suspended)
{
  gboolean suspended;

  if (G_UNLIKELY(log_source_is_dynamic_window_enabled(self)))
    window_size_increment = log_source_gather_dynamic_window_reclamation(self, window_size_increment);

  gsize old_window_size = _window_size_add(self, window_size_increment, &suspended);
  gsize new_window_size = old_window_size + window_size_increment;

  msg_diagnostics("Window size adjustment",
                  evt_tag_int("old_window_size", old_window_size),
                  evt_tag_int("window_size_increment", window_size_increment),
                  evt_tag_str("suspended_before_increment", suspended ? "TRUE" : "FALSE"),
                  evt_tag_str("last_ack_type_is_suspended", last_ack_type_is_suspended ? "TRUE" : "FALSE"));

  gboolean need_to_resume_counter = !last_ack_type_is_suspended && suspended;
  if (need_to_resume_counter)
    window_size_counter_resume(&self->window_size);

  /* Wake the source on one of two transitions:
   *  - the explicit destination-side suspend bit is being lifted (back-pressure
   *    released — old_window_size > 0 distinguishes this from the natural drain
   *    case where _is_suspended() was true only because the counter hit zero);
   *
   *  - enough slots have accumulated past the batching threshold since the
   *    window last ran out.  Threshold is clamped to a quarter of
   *    initial_window_size so sources with small windows still wake.
   */

  gboolean threshold_crossed = window_size_increment != 0 &&
                               old_window_size <= self->wakeup_threshold &&
                               new_window_size > self->wakeup_threshold;
  gboolean explicit_suspend_lifted = need_to_resume_counter && old_window_size > 0;
  if (threshold_crossed || explicit_suspend_lifted)
    log_source_wakeup(self);
}

static void
_flow_control_rate_adjust(LogSource *self, guint32 num_acked)
{
#ifdef SYSLOG_NG_HAVE_CLOCK_GETTIME
  guint32 prev_ack_count, cur_ack_count, last_ack_count;
  /* NOTE: this is racy. msg_ack may be executing in different writer
   * threads. I don't want to lock, all we need is an approximate value of
   * the ACK rate of the last couple of seconds.  */

  if (accurate_nanosleep && self->threaded)
    {
      prev_ack_count = self->ack_count;
      cur_ack_count = prev_ack_count + num_acked;
      self->ack_count = cur_ack_count;

      if ((prev_ack_count & ~0x3FFF) != (cur_ack_count & ~0x3FFF))
        {
          struct timespec now;
          gint64 diff;

          /* do this every once in a while, once in 16k messages should be fine */

          last_ack_count = self->last_ack_count;

          /* make sure that we have at least 16k messages to measure the rate
           * for.  Because of the race we may have last_ack_count ==
           * cur_ack_count if another thread already measured the same span */

          if (last_ack_count < cur_ack_count - 16383)
            {
              clock_gettime(CLOCK_MONOTONIC, &now);
              if (now.tv_sec > self->last_ack_rate_time.tv_sec + 6)
                {
                  /* last check was too far apart (at least 7 seconds), this
                   * means the rate is quite slow (less than 2340/sec).
                   * disable sleeping, we are far from being overloaded.
                   */

                  self->window_full_sleep_nsec = 0;
                  self->last_ack_rate_time = now;
                }
              else
                {

                  /* ok, we seem to be running at more than 2340 eps (e.g.
                   * 0.42msec/message), this means we do have a high rate.
                   * Since going back to the main loop is expensive, let's
                   * see how much time we should wait for a slot to clear
                   * from our window.
                   */

                  diff = timespec_diff_nsec(&now, &self->last_ack_rate_time);
                  self->window_full_sleep_nsec = (diff / (cur_ack_count - last_ack_count));
                  if (self->window_full_sleep_nsec > 1e6)
                    {
                      /* in case we'd be waiting for more than 1msec for
                       * another free slot in the window, let's go to
                       * background instead.  I don't expect this to ever
                       * happen, as we already calculated our message rate
                       * to be above 2340 eps, e.g.  less than 0.42msec /
                       * message.  With that said, I am pretty sure this
                       * could even be a g_assert_not_reached(), but just
                       * doing nothing is safer.
                       */

                      self->window_full_sleep_nsec = 0;
                    }
                  else
                    {
                      /* At this point we concluded that the destination
                       * draining the next message from the window is a
                       * short time period.  Instead of going back to sleep
                       * and then woken up, let's try to keep this source
                       * running.  This avoids the costs associated with the
                       * mainloop, and also, the latency associated with
                       * sleeping and waking up.  The first reduces CPU
                       * usage, the second increases parallelism.
                       *
                       * The algorithm here is to wait for about 16 messages
                       * to be emptied before going back to the main loop.
                       * The time is clamped to 1msec as we can't sleep for
                       * too long: that could potentially cause other
                       * sources to starve.
                       *
                       * NOTE: The limits in the algorithm above were
                       * increased to 16 messages/1msec, when we recognized
                       * that expensive parsing may take longer per message
                       * than we anticipated when the original algorithm was
                       * created (e.g.  message rates at the order of ~10k
                       * eps instead of ~100k eps).
                       */

                      self->window_full_sleep_nsec <<= 4;
                      if (self->window_full_sleep_nsec > 1e6)
                        self->window_full_sleep_nsec = 1e6;
                    }
                  self->last_ack_count = cur_ack_count;
                  self->last_ack_rate_time = now;
                }
            }
        }
    }
#endif
}

void
log_source_flow_control_adjust(LogSource *self, guint32 window_size_increment)
{
  _flow_control_window_size_adjust(self, window_size_increment, FALSE);
  _flow_control_rate_adjust(self, 1);
}

void
log_source_flow_control_adjust_when_suspended(LogSource *self, guint32 window_size_increment)
{
  _flow_control_window_size_adjust(self, window_size_increment, TRUE);
  _flow_control_rate_adjust(self, 1);
}

/*
 * Acks released between log_source_ack_batch_begin() and
 * log_source_ack_batch_end() are accumulated per source and applied in one
 * go: a single window adjustment and unref instead of one per message.  These
 * atomics hit cache lines that the source's thread writes for every message.
 * A batch of acks mostly comes from the same source, as the fifo moves
 * messages in per-thread chunks, so we only keep track of the last one.
 */
TLS_BLOCK_START
{
  gint ack_batch_depth;
  LogSource *ack_batch_source;
  guint32 ack_batch_count;
}
TLS_BLOCK_END;

#define ack_batch_depth  __tls_deref(ack_batch_depth)
#define ack_batch_source __tls_deref(ack_batch_source)
#define ack_batch_count  __tls_deref(ack_batch_count)

/* drop @count references at once, the caller owns all of them */
static void
_unref_many(LogSource *self, guint32 count)
{
  if (count > 1)
    g_atomic_counter_exchange_and_add(&self->super.ref_cnt, -(gint) (count - 1));
  log_pipe_unref(&self->super);
}

static void
_ack_batch_flush(void)
{
  LogSource *source = ack_batch_source;
  guint32 count = ack_batch_count;

  if (!source)
    return;

  ack_batch_source = NULL;
  ack_batch_count = 0;
  _flow_control_window_size_adjust(source, count, FALSE);
  _flow_control_rate_adjust(source, count);
  _unref_many(source, count);
}

void
log_source_ack_batch_begin(void)
{
  ack_batch_depth++;
}

void
log_source_ack_batch_end(void)
{
  g_assert(ack_batch_depth > 0);
  if (--ack_batch_depth == 0)
    _ack_batch_flush();
}

/* release the window slot and the source reference held by an acked message */
void
log_source_release_acked_msg(LogSource *self, AckType ack_type)
{
  if (ack_type == AT_SUSPENDED || ack_batch_depth == 0)
    {
      /* a deferred adjustment would lift the suspend again, keep the order */
      _ack_batch_flush();
      log_source_flow_control_adjust(self, 1);
      if (ack_type == AT_SUSPENDED)
        log_source_flow_control_suspend(self);
      log_pipe_unref(&self->super);
      return;
    }

  if (ack_batch_source != self)
    {
      _ack_batch_flush();
      ack_batch_source = self;
    }
  ack_batch_count++;
}

void
log_source_disable_bookmark_saving(LogSource *self)
{
  ack_tracker_disable_bookmark_saving(self->ack_tracker);
}

/**
 * log_source_msg_ack:
 *
 * This is running in the same thread as the _destination_, thus care must
 * be taken when manipulating the LogSource data structure.
 **/
static void
log_source_msg_ack(LogMessage *msg, AckType ack_type)
{
  AckTracker *ack_tracker = msg->ack_record->tracker;
  ack_tracker_manage_msg_ack(ack_tracker, msg, ack_type);
}

void
log_source_flow_control_suspend(LogSource *self)
{
  msg_debug("Source has been suspended",
            log_pipe_location_tag(&self->super),
            evt_tag_str("function", __FUNCTION__));

  window_size_counter_suspend(&self->window_size);
}

static void
_invalidate_resolved_peer(LogSource *self)
{
  self->resolved_peer.sec = -1;
  g_sockaddr_unref(self->resolved_peer.saddr);
  self->resolved_peer.saddr = NULL;
}

/* Peer addresses are never changed once created, so a reference is as
 * good as a copy.  Stream transports pass the same GSockAddr instance
 * with every message, which makes the comparison a pointer check. */
static gboolean
_is_resolved_peer_valid(LogSource *self, GSockAddr *saddr, gint64 sec)
{
  return self->resolved_peer.sec == sec && g_sockaddr_address_equal(saddr, self->resolved_peer.saddr);
}

static void
_store_resolved_peer(LogSource *self, GSockAddr *saddr, gint64 sec, const gchar *name, gsize name_len)
{
  if (name_len >= sizeof(self->resolved_peer.name))
    {
      _invalidate_resolved_peer(self);
      return;
    }

  GSockAddr *old_saddr = self->resolved_peer.saddr;
  self->resolved_peer.saddr = g_sockaddr_ref(saddr);
  g_sockaddr_unref(old_saddr);

  self->resolved_peer.sec = sec;
  memcpy(self->resolved_peer.name, name, name_len);
  self->resolved_peer.name[name_len] = 0;
  self->resolved_peer.name_len = name_len;
}

/* The name is reused only within the second it was resolved in, so that
 * changes in DNS (or the DNS cache expiring an entry) are noticed the same
 * way as if we resolved it for every message. */
static const gchar *
_resolve_peer_hostname(LogSource *self, LogMessage *msg, gsize *name_len)
{
  gint64 sec = msg->timestamps[LM_TS_RECVD].ut_sec;

  if (!_is_resolved_peer_valid(self, msg->saddr, sec))
    {
      gsize len;
      const gchar *name = resolve_sockaddr_to_hostname(&len, msg->saddr, &self->options->host_resolve_options);

      _store_resolved_peer(self, msg->saddr, sec, name, len);
      if (self->resolved_peer.sec != sec)
        {
          *name_len = len;
          return name;
        }
    }
  *name_len = self->resolved_peer.name_len;
  return self->resolved_peer.name;
}

void
log_source_mangle_hostname(LogSource *self, LogMessage *msg)
{
  const gchar *resolved_name;
  gsize resolved_name_len;
  const gchar *orig_host;

  resolved_name = _resolve_peer_hostname(self, msg, &resolved_name_len);
  log_msg_set_value(msg, LM_V_HOST_FROM, resolved_name, resolved_name_len);

  orig_host = log_msg_get_value(msg, LM_V_HOST, NULL);
  if (!self->options->keep_hostname || !orig_host || !orig_host[0])
    {
      gchar host[256];
      gint host_len = -1;
      if (G_UNLIKELY(self->options->chain_hostnames))
        {
          msg->flags |= LF_CHAINED_HOSTNAME;
          if (msg->flags & LF_LOCAL)
            {
              /* local */
              host_len = g_snprintf(host, sizeof(host), "%s@%s", self->options->group_name, resolved_name);
            }
          else if (!orig_host || !orig_host[0])
            {
              /* remote && no hostname */
              host_len = g_snprintf(host, sizeof(host), "%s/%s", resolved_name, resolved_name);
            }
          else
            {
              /* everything else, append source hostname */
              host_len = g_snprintf(host, sizeof(host), "%s/%s", orig_host, resolved_name);
            }
          if (host_len >= sizeof(host))
            host_len = sizeof(host) - 1;
          log_msg_set_value(msg, LM_V_HOST, host, host_len);
        }
      else
        {
          log_msg_set_value(msg, LM_V_HOST, resolved_name, resolved_name_len);
        }
    }
}

static inline void
_create_ack_tracker_if_not_exists(LogSource *self)
{
  if (!self->ack_tracker)
    {
      if (!self->ack_tracker_factory)
        self->ack_tracker_factory = instant_ack_tracker_bookmarkless_factory_new();
      self->ack_tracker = ack_tracker_factory_create(self->ack_tracker_factory, self);
    }
}

/* NOTE: window related stats are unregistered separately from the rest of
 * the counters, as they may be used even after deinit(): when messages are
 * still being dispatched at the destination.  */
static void
_register_window_stats(LogSource *self)
{
  gint level = log_pipe_is_internal(&self->super) ? STATS_LEVEL3 : self->options->stats_level;

  stats_lock();
  stats_register_counter(STATS_LEVEL4, self->metrics.window_available_key, SC_TYPE_SINGLE_VALUE,
                         &self->metrics.window_available);
  stats_register_counter(STATS_LEVEL4, self->metrics.window_capacity_key, SC_TYPE_SINGLE_VALUE,
                         &self->metrics.window_capacity);
  stats_register_counter(level, self->metrics.window_full_total_key, SC_TYPE_SINGLE_VALUE,
                         &self->metrics.window_full_total);

  stats_counter_set(self->metrics.window_available, window_size_counter_get(&self->window_size, NULL));
  stats_counter_set(self->metrics.window_capacity, self->full_window_size);
  stats_unlock();
}

static void
_unregister_window_stats(LogSource *self)
{
  stats_lock();
  stats_unregister_counter(self->metrics.window_available_key, SC_TYPE_SINGLE_VALUE, &self->metrics.window_available);
  stats_unregister_counter(self->metrics.window_capacity_key, SC_TYPE_SINGLE_VALUE, &self->metrics.window_capacity);
  stats_unregister_counter(self->metrics.window_full_total_key, SC_TYPE_SINGLE_VALUE, &self->metrics.window_full_total);
  stats_unlock();
}

static inline void
_register_aggregated_stats(LogSource *self)
{
  gint level = log_pipe_is_internal(&self->super) ? STATS_LEVEL3 : STATS_LEVEL2;

  stats_aggregator_lock();
  stats_register_aggregator_hist(level, self->metrics.processing_latency_key, round_to_log2(1), 14,
                                 &self->metrics.processing_latency);
  stats_aggregator_unlock();
}

static inline void
_unregister_aggregated_stats(LogSource *self)
{
  stats_aggregator_lock();
  stats_unregister_aggregator(&self->metrics.processing_latency);
  stats_aggregator_unlock();
}

static void
_register_counters(LogSource *self)
{
  stats_lock();

  gint level = log_pipe_is_internal(&self->super) ? STATS_LEVEL3 : self->options->stats_level;

  stats_register_counter(level, self->metrics.recvd_messages_key, SC_TYPE_SINGLE_VALUE, &self->metrics.recvd_messages);

  StatsClusterKey sc_key;
  gchar stats_instance[1024];
  const gchar *instance_name = stats_cluster_key_builder_format_legacy_stats_instance(self->metrics.stats_kb,
                               stats_instance, sizeof(stats_instance));

  stats_cluster_logpipe_key_legacy_set(&sc_key, self->options->stats_source | SCS_SOURCE, self->stats_id,
                                       instance_name);
  stats_register_counter(level, &sc_key, SC_TYPE_STAMP, &self->metrics.last_message_seen);


  stats_unlock();

  _register_window_stats(self);
  _register_aggregated_stats(self);
  stats_byte_counter_init(&self->metrics.recvd_bytes, self->metrics.recvd_bytes_key, level, SBCP_KIB);
}

static void
_unregister_counters(LogSource *self)
{
  stats_byte_counter_deinit(&self->metrics.recvd_bytes, self->metrics.recvd_bytes_key);
  _unregister_aggregated_stats(self);

  stats_lock();

  stats_unregister_counter(self->metrics.recvd_messages_key, SC_TYPE_SINGLE_VALUE, &self->metrics.recvd_messages);

  StatsClusterKey sc_key;
  gchar stats_instance[1024];
  const gchar *instance_name = stats_cluster_key_builder_format_legacy_stats_instance(self->metrics.stats_kb,
                               stats_instance, sizeof(stats_instance));

  stats_cluster_logpipe_key_legacy_set(&sc_key, self->options->stats_source | SCS_SOURCE, self->stats_id,
                                       instance_name);
  stats_unregister_counter(&sc_key, SC_TYPE_STAMP, &self->metrics.last_message_seen);

  stats_unlock();
}

static void
_deallocate_counter_keys(LogSource *self)
{
  stats_cluster_key_free(self->metrics.recvd_messages_key);
  stats_cluster_key_free(self->metrics.recvd_bytes_key);
  stats_cluster_key_free(self->metrics.window_available_key);
  stats_cluster_key_free(self->metrics.window_capacity_key);
  stats_cluster_key_free(self->metrics.window_full_total_key);
  stats_cluster_key_free(self->metrics.processing_latency_key);
}

static void
_allocate_counter_keys(LogSource *self)
{
  /* don't initialize keys multiple times */
  if (self->metrics.recvd_messages_key)
    _deallocate_counter_keys(self);

  StatsClusterKeyBuilder *kb = self->metrics.stats_kb;

  stats_cluster_key_builder_add_label(kb, stats_cluster_label("id", self->stats_id));
  stats_cluster_key_builder_push(kb);
  {
    gchar stats_instance[1024];
    const gchar *instance_name = stats_cluster_key_builder_format_legacy_stats_instance(kb,
                                 stats_instance, sizeof(stats_instance));
    stats_cluster_key_builder_set_name(kb, METRIC(input_events_total));
    stats_cluster_key_builder_set_legacy_alias(kb, self->options->stats_source | SCS_SOURCE,
                                               self->stats_id, instance_name);
    stats_cluster_key_builder_set_legacy_alias_name(kb, "processed");
    self->metrics.recvd_messages_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(input_event_bytes_total));
    self->metrics.recvd_bytes_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(event_processing_latency_seconds));
    stats_cluster_key_builder_add_label(kb, stats_cluster_label("measurement_point", "input"));
    stats_cluster_key_builder_set_unit(kb, SCU_MILLISECONDS);
    self->metrics.processing_latency_key = stats_cluster_key_builder_build_hist(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    if (stats_check_level(STATS_LEVEL4))
      {
        if (self->name)
          stats_cluster_key_builder_add_label(kb, stats_cluster_label("connection", self->name));
      }
    else
      {
        /* whiteout peer_address so we get a less granular time series */
        stats_cluster_key_builder_add_label(kb, stats_cluster_label("peer_address", ""));
      }

    stats_cluster_key_builder_set_name(kb, METRIC(input_window_available));
    self->metrics.window_available_key = stats_cluster_key_builder_build_single(kb);

    stats_cluster_key_builder_set_name(kb, METRIC(input_window_capacity));
    self->metrics.window_capacity_key = stats_cluster_key_builder_build_single(kb);

    stats_cluster_key_builder_set_name(kb, METRIC(input_window_full_total));
    self->metrics.window_full_total_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);
}

gboolean
log_source_init(LogPipe *s)
{
  LogSource *self = (LogSource *) s;

  _create_ack_tracker_if_not_exists(self);
  if (!ack_tracker_init(self->ack_tracker))
    {
      msg_error("Failed to initialize AckTracker");
      return FALSE;
    }

  _allocate_counter_keys(self);
  _register_counters(self);

  return TRUE;
}

gboolean
log_source_deinit(LogPipe *s)
{
  LogSource *self = (LogSource *) s;
  ack_tracker_deinit(self->ack_tracker);

  _unregister_counters(self);

  return TRUE;
}

static void
_log_source_track_msg(LogSource *self, LogMessage *msg, LogPathOptions *path_options)
{
  ack_tracker_track_msg(self->ack_tracker, msg);

  /* NOTE: we start by enabling flow-control, thus we need an acknowledgement */
  path_options->ack_needed = TRUE;
  log_msg_ref(msg);
  log_msg_add_ack(msg, path_options);
  msg->ack_func = log_source_msg_ack;

  gint old_window_size = _window_size_sub(self, 1, NULL);

  if (G_UNLIKELY(old_window_size == 1))
    {
      msg_debug("Source has been suspended",
                log_pipe_location_tag(&self->super),
                evt_tag_str("function", __FUNCTION__));
    }

  /*
   * NOTE: this assertion validates that the source is not overflowing its
   * own flow-control window size, decreased above, by the atomic statement.
   *
   * If the _old_ value is zero, that means that the decrement operation
   * above has decreased the value to -1.
   */

  g_assert(old_window_size > 0);
}

static void
_log_source_post(LogSource *self, LogMessage *msg, FilterXEvalContext *filterx_context)
{
  if (valgrind_get_instrumentation_mode() == VALGRIND_INSTRUMENTATION_MESSAGES)
    valgrind_start_instrumentation();

  GlobalConfig *cfg = log_pipe_get_config(&self->super);

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.flow_control_requested = cfg->flow_control;
  path_options.filterx_context = filterx_context;

  if (path_options.flow_control_requested)
    msg_trace("Enabling flow control", log_pipe_location_tag(&self->super), evt_tag_msg_reference(msg));

  _log_source_track_msg(self, msg, &path_options);

  ScratchBuffersMarker mark;
  scratch_buffers_mark(&mark);
  log_pipe_queue(&self->super, msg, &path_options);
  scratch_buffers_reclaim_marked(mark);

  if (valgrind_get_instrumentation_mode() == VALGRIND_INSTRUMENTATION_MESSAGES)
    valgrind_stop_instrumentation();
}

void
log_source_drop(LogSource *self, LogMessage *msg)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  _log_source_track_msg(self, msg, &path_options);
  log_msg_drop(msg, &path_options, AT_PROCESSED);
}

void
log_source_post(LogSource *self, LogMessage *msg)
{
  _log_source_post(self, msg, NULL);
}

void
log_source_post_with_filterx_context(LogSource *self, LogMessage *msg, FilterXEvalContext *filterx_context)
{
  _log_source_post(self, msg, filterx_context);
}

static void
log_source_override_host(LogSource *self, LogMessage *msg)
{
  if (self->options->host_override_len < 0)
    self->options->host_override_len = strlen(self->options->host_override);
  log_msg_set_value(msg, LM_V_HOST, self->options->host_override, self->options->host_override_len);
}

static void
log_source_override_program(LogSource *self, LogMessage *msg)
{
  if (self->options->program_override_len < 0)
    self->options->program_override_len = strlen(self->options->program_override);
  log_msg_set_value(msg, LM_V_PROGRAM, self->options->program_override, self->options->program_override_len);
}

static gchar *
_get_pid_string(void)
{
#define MAX_PID_CHAR_COUNT 20 /* max PID on 64 bit systems is 2^64 - 1, which is 19 characters, +1 for terminating 0 */

  static gchar pid_string[MAX_PID_CHAR_COUNT];

  if (pid_string[0] == '\0')
    {
#ifdef _WIN32
      g_snprintf(pid_string, MAX_PID_CHAR_COUNT, "%lu", GetCurrentProcessId());
#else
      g_snprintf(pid_string, MAX_PID_CHAR_COUNT, "%d", getpid());
#endif
    }

  return pid_string;
}

static inline void
_update_processing_latency(LogSource *self, UnixTime *recvd_stamp)
{
  if (!self->metrics.processing_latency)
    return;

  UnixTime now;
  unix_time_set_precise_now(&now);

  gint64 processing_latency = unix_time_diff_in_msec(&now, recvd_stamp);
  stats_aggregator_add_data_point(self->metrics.processing_latency, processing_latency);
}

static void
log_source_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  LogSource *self = (LogSource *) s;
  gint i;

  msg_set_context(msg);

  msg_diagnostics(">>>>>> Source side message processing begin",
                  log_pipe_location_tag(s),
                  evt_tag_msg_reference(msg));

  /* $HOST setup */
  log_source_mangle_hostname(self, msg);

  if (self->options->use_syslogng_pid)
    log_msg_set_value(msg, LM_V_PID, _get_pid_string(), -1);

  /* source specific tags */
  if (self->options->tags)
    {
      for (i = 0; i < self->options->tags->len; i++)
        {
          log_msg_set_tag_by_id(msg, g_array_index(self->options->tags, LogTagId, i));
        }
    }

  log_msg_set_tag_by_id(msg, self->options->source_group_tag);

  if (self->options->host_override)
    log_source_override_host(self, msg);

  if (self->options->program_override)
    log_source_override_program(self, msg);

  msg_stats_update_counters(self->stats_id, msg);

  /* message setup finished, send it out */

  guint64 rcptid = msg->rcptid;

  stats_counter_inc_batched(self->metrics.recvd_messages);
  stats_counter_set_time(self->metrics.last_message_seen, msg->timestamps[LM_TS_RECVD].ut_sec);
  stats_byte_counter_add(&self->metrics.recvd_bytes, msg->recvd_rawmsg_size);
  UnixTime recvd_stamp = msg->timestamps[LM_TS_RECVD];
  log_pipe_forward_msg(s, msg, path_options);
  _update_processing_latency(self, &recvd_stamp);

  if (accurate_nanosleep && self->threaded && self->window_full_sleep_nsec > 0 && !log_source_free_to_send(self))
    {
      struct timespec ts;

      /* wait one 0.1msec in the hope that the buffer clears up */
      ts.tv_sec = 0;
      ts.tv_nsec = self->window_full_sleep_nsec;
      nanosleep(&ts, NULL);
    }
  msg_diagnostics("<<<<<< Source side message processing finish",
                  log_pipe_location_tag(s),
                  evt_tag_printf("msg", "%p", msg),
                  evt_tag_printf("rcptid", "%" G_GUINT64_FORMAT, rcptid));

  msg_set_context(NULL);
}

static void
_initialize_window(LogSource *self, gint init_window_size)
{
  window_size_counter_set(&self->window_size, init_window_size);
  self->initial_window_size = init_window_size;
  self->full_window_size = init_window_size;
  self->wakeup_threshold = MIN((gsize) LOG_SOURCE_WAKEUP_BATCH_SIZE, init_window_size / 4);

  self->window_initialized = TRUE;
}

static gboolean
_is_window_initialized(LogSource *self)
{
  return self->window_initialized;
}

static void
_set_metric_options(LogSource *self, const gchar *stats_id, StatsClusterKeyBuilder *kb)
{
  g_free(self->stats_id);
  self->stats_id = stats_id ? g_strdup(stats_id) : NULL;

  if (self->metrics.stats_kb)
    stats_cluster_key_builder_free(self->metrics.stats_kb);

  self->metrics.stats_kb = kb ? : stats_cluster_key_builder_new();

}

void
log_source_set_options(LogSource *self, LogSourceOptions *options,
                       const gchar *stats_id, StatsClusterKeyBuilder *kb,
                       gboolean threaded, LogExprNode *expr_node)
{
  /* NOTE: we don't adjust window_size even in case it was changed in the
   * configuration and we received a SIGHUP.  This means that opened
   * connections will not have their window_size changed. */

  if (!_is_window_initialized(self))
    _initialize_window(self, options->init_window_size);

  self->options = options;
  _invalidate_resolved_peer(self);
  _set_metric_options(self, stats_id, kb);
  self->threaded = threaded;

  log_pipe_detach_expr_node(&self->super);
  log_pipe_attach_expr_node(&self->super, expr_node);
}

void
log_source_set_ack_tracker_factory(LogSource *self, AckTrackerFactory *factory)
{
  ack_tracker_factory_unref(self->ack_tracker_factory);
  self->ack_tracker_factory = factory;
}

void
log_source_set_name(LogSource *self, const gchar *name)
{
  g_free(self->name);
  self->name = name ? g_strdup(name) : NULL;
}

void
log_source_init_instance(LogSource *self, GlobalConfig *cfg)
{
  log_pipe_init_instance(&self->super, cfg);
  self->super.queue = log_source_queue;
  self->super.free_fn = log_source_free;
  self->super.init = log_source_init;
  self->super.deinit = log_source_deinit;
  self->window_initialized = FALSE;
  _invalidate_resolved_peer(self);
  self->ack_tracker_factory = instant_ack_tracker_bookmarkless_factory_new();
  self->ack_tracker = NULL;
}

static gpointer
_destroy_dynamic_window_cb(gpointer c)
{
  LogSource *self = (LogSource *) c;
  log_source_destroy_dynamic_window(self);

  return NULL;
}

void
log_source_free(LogPipe *s)
{
  LogSource *self = (LogSource *) s;

  ack_tracker_free(self->ack_tracker);
  self->ack_tracker = NULL;

  g_free(self->name);
  g_free(self->stats_id);
  _invalidate_resolved_peer(self);

  /* free() may run in a destination thread (last acked message) */
  if (G_UNLIKELY(log_source_is_dynamic_window_enabled(self)))
    main_loop_call(_destroy_dynamic_window_cb, self, TRUE);

  _unregister_window_stats(self);
  _deallocate_counter_keys(self);
  stats_cluster_key_builder_free(self->metrics.stats_kb);

  log_pipe_detach_expr_node(&self->super);
  log_pipe_free_method(s);

  ack_tracker_factory_unref(self->ack_tracker_factory);
}

void
log_source_options_defaults(LogSourceOptions *options)
{
  options->init_window_size = -1;
  options->keep_hostname = -1;
  options->chain_hostnames = -1;
  options->keep_timestamp = -1;
  options->program_override_len = -1;
  options->host_override_len = -1;
  options->tags = NULL;
  options->read_old_records = TRUE;
  host_resolve_options_defaults(&options->host_resolve_options);
}

/* NOTE: _init needs to be idempotent when called multiple times w/o invoking _destroy */
void
log_source_options_init(LogSourceOptions *options, GlobalConfig *cfg, const gchar *group_name)
{
  gchar *source_group_name;

  if (options->init_window_size == -1)
    options->init_window_size = 100;
  if (options->keep_hostname == -1)
    options->keep_hostname = cfg->keep_hostname;
  if (options->chain_hostnames == -1)
    options->chain_hostnames = cfg->chain_hostnames;
  if (options->keep_timestamp == -1)
    options->keep_timestamp = cfg->keep_timestamp;
  options->group_name = group_name;

  source_group_name = g_strdup_printf(".source.%s", group_name);
  options->source_group_tag = log_tags_get_by_name(source_group_name);
  g_free(source_group_name);
  host_resolve_options_init(&options->host_resolve_options, &cfg->host_resolve_options);
}

void
log_source_options_destroy(LogSourceOptions *options)
{
  host_resolve_options_destroy(&options->host_resolve_options);
  if (options->program_override)
    g_free(options->program_override);
  if (options->host_override)
    g_free(options->host_override);
  if (options->tags)
    {
      g_array_free(options->tags, TRUE);
      options->tags = NULL;
    }
}

void
log_source_options_set_tags(LogSourceOptions *options, GList *tags)
{
  LogTagId id;

  if (!options->tags)
    options->tags = g_array_new(FALSE, FALSE, sizeof(LogTagId));

  while (tags)
    {
      id = log_tags_get_by_name((gchar *) tags->data);
      g_array_append_val(options->tags, id);

      g_free(tags->data);
      tags = g_list_delete_link(tags, tags);
    }
}

void
log_source_global_init(void)
{
  accurate_nanosleep = check_nanosleep();
  if (!accurate_nanosleep)
    {
      msg_debug("nanosleep() is not accurate enough to introduce minor stalls on the reader side, multi-threaded performance may be affected");
    }
}
