/*
 * Copyright (c) 2013, 2014 Balabit
 * Copyright (c) 2013, 2014 Gergely Nagy <algernon@balabit.hu>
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

#ifndef LOGTHRDESTDRV_H
#define LOGTHRDESTDRV_H

#include "syslog-ng.h"
#include "driver.h"
#include "stats/stats-registry.h"
#include "stats/aggregator/stats-aggregator.h"
#include "stats/stats-compat.h"
#include "stats/stats-cluster-key-builder.h"
#include "logqueue.h"
#include "seqnum.h"
#include "mainloop-threaded-worker.h"
#include "timeutils/misc.h"
#include "template/templates.h"
#include "endpoint/endpoint.h"

#include <iv.h>
#include <iv_event.h>
#include <time.h>

typedef enum
{
  /* flush modes */

  /* flush the infligh messages */
  LTF_FLUSH_NORMAL,

  /* expedite flush, to be used at reload, when the persistency of the queue
   * contents is ensured */
  LTF_FLUSH_EXPEDITE,
} LogThreadedFlushMode;

typedef enum
{
  LTR_DROP,
  LTR_ERROR,
  LTR_EXPLICIT_ACK_MGMT,
  LTR_SUCCESS,
  LTR_QUEUED,
  LTR_NOT_CONNECTED,
  LTR_RETRY,
  LTR_MAX
} LogThreadedResult;

enum
{
  LTDF_SEQNUM_ALL = 0x0001,
  LTDF_SEQNUM = 0x0002,
  /* NOTE: everything >= 0x1000 is driver specific */
};

typedef struct _LogThreadedDestDriver LogThreadedDestDriver;
typedef struct _LogThreadedDestWorker LogThreadedDestWorker;

struct _LogThreadedDestWorker
{
  MainLoopThreadedWorker thread;
  LogQueue *queue;
  struct iv_task  do_work;
  struct iv_event wake_up_event;
  /* wake_up_event is registered, see log_threaded_dest_driver_wake_up_workers() */
  gboolean wake_up_event_ready;
  struct iv_event shutdown_event;
  struct iv_timer timer_reopen;
  struct iv_timer timer_throttle;
  struct iv_timer timer_flush;

  LogThreadedDestDriver *owner;

  gint worker_index;
  gboolean connected;
  gint batch_size;
  gint rewound_batch_size;
  gint retries_on_error_counter;
  guint retries_counter;
  gint32 seq_num;
  struct timespec last_flush_time;
  struct timespec last_msg_insert_time;
  gboolean enable_batching;
  gboolean suspended;
  time_t time_reopen;

  gboolean unreachable;

  /* optional, set by the driver using log_threaded_dest_worker_set_endpoint() */
  LogDestEndpointReporter endpoint_reporter;

  struct
  {
    GString *last_key;
  } partitioning;

  struct
  {
    StatsByteCounter written_bytes;
    StatsCounterItem *output_unreachable;

    /* book keeping */
    StatsClusterKey *output_event_bytes_key;
    StatsClusterKey *output_unreachable_key;
  } metrics;

  gboolean (*init)(LogThreadedDestWorker *s);
  void (*deinit)(LogThreadedDestWorker *s);
  gboolean (*connect)(LogThreadedDestWorker *s);
  void (*disconnect)(LogThreadedDestWorker *s);
  LogThreadedResult (*insert)(LogThreadedDestWorker *s, LogMessage *msg);
  LogThreadedResult (*flush)(LogThreadedDestWorker *s, LogThreadedFlushMode mode);
  void (*free_fn)(LogThreadedDestWorker *s);
};

const gchar *log_threaded_result_to_str(LogThreadedResult self);

typedef struct _LogThreadedDestPartitionStats
{
  struct timespec last_rescale;
  GHashTable *partitions;
  GPtrArray *orphans;
} LogThreadedDestPartitionStats;

struct _LogThreadedDestDriver
{
  LogDestDriver super;

  struct
  {
    StatsCounterItem *dropped_messages;
    StatsCounterItem *processed_messages;
    StatsCounterItem *written_messages;
    StatsCounterItem *output_event_retries;
    StatsCounterItem *active_partitions;
    StatsCounterItem *workers;
    StatsCounterItem *batch_timedout;

    StatsAggregator *message_latency;
    StatsAggregator *event_size_hist;
    StatsAggregator *batch_size_events_hist;
    StatsAggregator *batch_size_bytes_hist;
    StatsAggregator *request_latency_hist;
    StatsAggregator *CPS;

    /* book keeping */
    StatsClusterKey *output_events_key;
    StatsClusterKey *processed_key;
    StatsClusterKey *output_event_retries_key;
    StatsClusterKey *active_partitions_key;
    StatsClusterKey *workers_key;
    StatsClusterKey *batch_size_bytes_hist_key;
    StatsClusterKey *batch_size_events_hist_key;
    StatsClusterKey *batch_timedout_key;
    StatsClusterKey *message_latency_key;
    StatsClusterKey *event_size_hist_key;
    StatsClusterKey *request_latency_hist_key;
    StatsClusterKey *CPS_key;
  } metrics;

  gint batch_lines;
  gint batch_timeout;
  gint batch_idle_timeout;

  gboolean under_termination;
  time_t time_reopen;
  gint retries_on_error_max;
  guint retries_max;

  struct
  {
    LogThreadedDestWorker *(*construct)(LogThreadedDestDriver *s, gint worker_index);

    /* this is a compatibility layer that can be removed once all drivers have
     * been migrated to the use of LogThreadedDestWorker based interface.
     * Right now, if a driver is not overriding the Worker instance, we would
     * be calling these methods from the functions named `_compat_*()`. */
    LogThreadedDestWorker instance;
    void (*thread_init)(LogThreadedDestDriver *s);
    void (*thread_deinit)(LogThreadedDestDriver *s);
    gboolean (*connect)(LogThreadedDestDriver *s);
    void (*disconnect)(LogThreadedDestDriver *s);
    LogThreadedResult (*insert)(LogThreadedDestDriver *s, LogMessage *msg);
    LogThreadedResult (*flush)(LogThreadedDestDriver *s);
  } worker;

  LogThreadedDestWorker **workers;
  gint num_workers;
  gint created_workers;
  guint last_worker;

  /* optional, for drivers whose workers report to no endpoint: whether
   * the driver can deliver at all (e.g. not all of its servers are known
   * to be down), consulted for flags(destination-failover) messages, may
   * run in any thread */
  gboolean (*is_reachable)(LogThreadedDestDriver *self);
  GMutex wake_up_lock;

  /* the endpoint the workers report to, see log_threaded_dest_driver_set_endpoint() */
  struct
  {
    gchar *transport;
    gchar *address;
    gchar *url;
  } endpoint;

  gboolean flush_on_key_change;
  gboolean worker_partition_autoscaling;
  gint worker_partition_autoscaling_wfo;
  LogTemplate *worker_partition_key;
  LogTemplate *worker_partition_buckets;
  LogThreadedDestPartitionStats partition_stats;
  GMutex partition_stats_lock;

  gint stats_source;

  /* this counter is not thread safe if there are multiple worker threads,
   * in that case, one needs to use LogThreadedDestWorker->seq_num, which is
   * static for a single insert() invocation, whereas this might be
   * increased in parallel by the multiple threads. */

  gint32 shared_seq_num;
  guint32 flags;

  const gchar *(*format_stats_key)(LogThreadedDestDriver *s, StatsClusterKeyBuilder *kb);
};

static inline gboolean
log_threaded_dest_worker_init(LogThreadedDestWorker *self)
{
  if (self->init)
    return self->init(self);
  return TRUE;
}

static inline void
log_threaded_dest_worker_deinit(LogThreadedDestWorker *self)
{
  if (self->deinit)
    self->deinit(self);
}

static inline gboolean
log_threaded_dest_worker_connect(LogThreadedDestWorker *self)
{
  if (self->connect)
    self->connected = self->connect(self);
  else
    self->connected = TRUE;

  return self->connected;
}

static inline void
log_threaded_dest_worker_disconnect(LogThreadedDestWorker *self)
{
  if (self->disconnect)
    self->disconnect(self);
  self->connected = FALSE;
}

static inline void
log_threaded_dest_worker_update_message_latency(LogThreadedDestWorker *self, LogMessage *msg)
{
  if (!self->owner->metrics.message_latency)
    return;

  UnixTime now;
  unix_time_set_precise_now(&now);

  gint64 message_latency = unix_time_diff_in_msec(&now, &msg->timestamps[LM_TS_RECVD]);
  stats_aggregator_add_data_point(self->owner->metrics.message_latency, message_latency);
}


static inline LogThreadedResult
log_threaded_dest_worker_insert(LogThreadedDestWorker *self, LogMessage *msg)
{
  if ((self->owner->flags & LTDF_SEQNUM) &&
      ((self->owner->flags & LTDF_SEQNUM_ALL) || (msg->flags & LF_LOCAL)))
    {
      if (self->owner->num_workers > 1)
        self->seq_num = step_sequence_number_atomic(&self->owner->shared_seq_num);
      else
        self->seq_num = step_sequence_number(&self->owner->shared_seq_num);
    }
  else
    self->seq_num = 0;

  LogThreadedResult result = self->insert(self, msg);

  if (result == LTR_QUEUED || result == LTR_SUCCESS || result == LTR_EXPLICIT_ACK_MGMT)
    log_threaded_dest_worker_update_message_latency(self, msg);

  return result;
}

static inline LogThreadedResult
log_threaded_dest_worker_flush(LogThreadedDestWorker *self, LogThreadedFlushMode mode)
{
  LogThreadedResult result = LTR_SUCCESS;
  gsize batch_size = self->batch_size;

  if (self->flush)
    result = self->flush(self, mode);

  iv_validate_now();

  struct timespec now = iv_now;
  glong request_latency = timespec_diff_msec(&now, &self->last_flush_time);
  self->last_flush_time = now;

  if (result == LTR_SUCCESS)
    {
      stats_aggregator_add_data_point(self->owner->metrics.batch_size_events_hist, batch_size);
      stats_aggregator_add_data_point(self->owner->metrics.request_latency_hist, request_latency);
    }
  return result;
}

/* function for drivers that are not yet using the worker API */
static inline LogThreadedResult
log_threaded_dest_driver_flush(LogThreadedDestDriver *self)
{
  return log_threaded_dest_worker_flush(&self->worker.instance, LTF_FLUSH_NORMAL);
}

static inline void
log_threaded_dest_driver_set_worker_partition_autoscaling(LogDriver *s, gboolean partition_autoscaling)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->worker_partition_autoscaling = partition_autoscaling;
}

static inline void
log_threaded_dest_driver_set_worker_partition_autoscaling_wfo(LogDriver *s, gint wfo)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->worker_partition_autoscaling_wfo = wfo;
}

void log_threaded_dest_worker_ack_messages(LogThreadedDestWorker *self, gint batch_size);
void log_threaded_dest_worker_drop_messages(LogThreadedDestWorker *self, gint batch_size);
void log_threaded_dest_worker_rewind_messages(LogThreadedDestWorker *self, gint batch_size);
void log_threaded_dest_worker_wakeup_when_suspended(LogThreadedDestWorker *self);
gboolean log_threaded_dest_worker_init_method(LogThreadedDestWorker *self);
void log_threaded_dest_worker_deinit_method(LogThreadedDestWorker *self);
void log_threaded_dest_worker_init_instance(LogThreadedDestWorker *self,
                                            LogThreadedDestDriver *owner,
                                            gint worker_index);
void log_threaded_dest_worker_free_method(LogThreadedDestWorker *self);
void log_threaded_dest_worker_free(LogThreadedDestWorker *self);
void log_threaded_dest_worker_set_endpoint(LogThreadedDestWorker *self, LogDestEndpoint *endpoint);

/* The endpoint all workers send to, so that each reports to it, unless
 * the driver sets the endpoint of its workers on its own.  Call before
 * log_threaded_dest_driver_init_method(). */
void log_threaded_dest_driver_set_endpoint(LogThreadedDestDriver *self, const gchar *transport,
                                           const gchar *host, gint port);
void log_threaded_dest_driver_set_endpoint_url(LogThreadedDestDriver *self, const gchar *url);

/* makes the workers retry right away, e.g. when the driver learns that
 * one of its servers became reachable; may run in any thread */
void log_threaded_dest_driver_wake_up_workers(LogThreadedDestDriver *self);

void log_threaded_dest_worker_written_bytes_add(LogThreadedDestWorker *self, gsize b);
void log_threaded_dest_driver_insert_msg_length_stats(LogThreadedDestDriver *self, gsize len);
void log_threaded_dest_driver_insert_batch_length_stats(LogThreadedDestDriver *self, gsize len);
gboolean log_threaded_dest_driver_start_workers(LogThreadedDestDriver *self);

gboolean log_threaded_dest_driver_deinit_method(LogPipe *s);
gboolean log_threaded_dest_driver_init_method(LogPipe *s);
gboolean log_threaded_dest_driver_pre_config_init_method(LogPipe *s);
gboolean log_threaded_dest_driver_post_config_init_method(LogPipe *s);

void log_threaded_dest_driver_init_instance(LogThreadedDestDriver *self, GlobalConfig *cfg);
void log_threaded_dest_driver_free(LogPipe *s);

void log_threaded_dest_driver_set_max_retries_on_error(LogDriver *s, gint max_retries);
void log_threaded_dest_driver_set_num_workers(LogDriver *s, gint num_workers);
void log_threaded_dest_driver_set_worker_partition_key_ref(LogDriver *s, LogTemplate *key);
void log_threaded_dest_driver_set_worker_partition_buckets_ref(LogDriver *s, LogTemplate *buckets);
void log_threaded_dest_driver_set_flush_on_worker_key_change(LogDriver *s, gboolean f);
void log_threaded_dest_driver_set_batch_lines(LogDriver *s, gint batch_lines);
void log_threaded_dest_driver_set_batch_timeout(LogDriver *s, gint batch_timeout);
void log_threaded_dest_driver_set_batch_idle_timeout(LogDriver *s, gint batch_idle_timeout);
void log_threaded_dest_driver_set_time_reopen(LogDriver *s, time_t time_reopen);
gboolean log_threaded_dest_driver_process_flag(LogDriver *driver, const gchar *flag);

#endif
