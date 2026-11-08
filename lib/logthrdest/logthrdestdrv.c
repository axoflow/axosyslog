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

#include "stats/stats-cluster-logpipe.h"
#include "stats/stats-cluster-single.h"
#include "stats/aggregator/stats-aggregator-registry.h"
#include "logthrdestdrv.h"
#include "logmsg/logmsg-free-queue.h"
#include "seqnum.h"
#include "scratch-buffers.h"
#include "template/eval.h"
#include "mainloop-threaded-worker.h"
#include "compat/pow2.h"
#include "str-format.h"

#include <string.h>
#include <time.h>
#include <math.h>

#define MAX_RETRIES_ON_ERROR_DEFAULT 3
#define MAX_RETRIES_BEFORE_SUSPEND_DEFAULT 3

#define PARTITION_STATS_HALFLIFE (30.0)
/* 10 half-life period is considered inactive (rate has already decayed to zero) */
#define PARTITION_EXPIRATION_INTERVAL ((gint) (PARTITION_STATS_HALFLIFE * 10))
#define PARTITION_RESCALE_INTERVAL (10)

typedef struct _Partition
{
  gdouble rate;
  struct timespec last_update;
  gint worker_idx;
  gint num_of_workers;
} Partition;

static inline void
_partition_stats_create(LogThreadedDestPartitionStats *stats)
{
  stats->partitions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  stats->orphans = g_ptr_array_new_full(10, NULL);
}

static inline void
_partition_stats_destroy(LogThreadedDestPartitionStats *stats)
{
  g_hash_table_destroy(stats->partitions);
  stats->partitions = NULL;
  g_ptr_array_free(stats->orphans, TRUE);
  stats->orphans = NULL;
}

const gchar *
log_threaded_result_to_str(LogThreadedResult self)
{
  g_assert(self <= LTR_MAX);

  static const gchar *as_str[] = { "DROP",
                                   "ERROR",
                                   "EXPLICIT_ACK_MGMT",
                                   "SUCCESS",
                                   "QUEUED",
                                   "NOT_CONNECTED",
                                   "RETRY",
                                   "MAX"
                                 };

  return as_str[self];
}


void
log_threaded_dest_driver_set_batch_lines(LogDriver *s, gint batch_lines)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->batch_lines = batch_lines;
}

void
log_threaded_dest_driver_set_batch_timeout(LogDriver *s, gint batch_timeout)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->batch_timeout = batch_timeout;
}

void
log_threaded_dest_driver_set_batch_idle_timeout(LogDriver *s, gint batch_idle_timeout)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->batch_idle_timeout = batch_idle_timeout;
}

void
log_threaded_dest_driver_set_time_reopen(LogDriver *s, time_t time_reopen)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->time_reopen = time_reopen;
}

CfgFlagHandler log_threaded_dest_driver_flag_handlers[] =
{
  /* seqnum-all turns on seqnums */
  { "seqnum-all",      CFH_SET, offsetof(LogThreadedDestDriver, flags), LTDF_SEQNUM_ALL + LTDF_SEQNUM },
  { "no-seqnum-all",   CFH_CLEAR, offsetof(LogThreadedDestDriver, flags), LTDF_SEQNUM_ALL },
  { "seqnum",          CFH_SET, offsetof(LogThreadedDestDriver, flags), LTDF_SEQNUM },
  { "no-seqnum",       CFH_CLEAR, offsetof(LogThreadedDestDriver, flags), LTDF_SEQNUM },
  { NULL },
};

gboolean
log_threaded_dest_driver_process_flag(LogDriver *s, const gchar *flag)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;
  return cfg_process_flag(log_threaded_dest_driver_flag_handlers, self, flag);
}

/* LogThreadedDestWorker */

static gboolean
_has_endpoint(LogThreadedDestWorker *self)
{
  return self->endpoint_reporter.endpoint != NULL;
}

/* Read by the source threads in _lookup_worker() to keep
 * flags(destination-failover) messages off workers that cannot deliver.
 * A worker is unreachable from a failed connect or send until it delivers
 * a batch again or has nothing left to retry.
 *
 * NOTE: runs in the worker thread */
static void
_mark_unreachable(LogThreadedDestWorker *self, const gchar *reason)
{
  g_atomic_int_set(&self->unreachable, TRUE);
  if (_has_endpoint(self))
    log_dest_endpoint_reporter_failed(&self->endpoint_reporter, reason);
}

/* A successful connect() proves little for most threaded destinations,
 * some only prepare for sending in it: the endpoint learns about the worker
 * being reachable on the same terms as the worker itself.
 *
 * NOTE: runs in the worker thread, or wherever a driver acks messages */
static void
_mark_reachable(LogThreadedDestWorker *self)
{
  g_atomic_int_set(&self->unreachable, FALSE);
  if (_has_endpoint(self))
    log_dest_endpoint_reporter_connected(&self->endpoint_reporter);
}

static gboolean
_is_reachable(LogThreadedDestWorker *self)
{
  if (_has_endpoint(self))
    return log_dest_endpoint_reporter_is_reachable(&self->endpoint_reporter);
  if (self->owner->is_reachable && !self->owner->is_reachable(self->owner))
    return FALSE;
  return !g_atomic_int_get(&self->unreachable);
}

/* this should be used in combination with LTR_EXPLICIT_ACK_MGMT to actually confirm message delivery. */
void
log_threaded_dest_worker_ack_messages(LogThreadedDestWorker *self, gint batch_size)
{
  /* a delivered batch is the proof; an empty flush acks nothing and proves nothing */
  if (batch_size > 0)
    _mark_reachable(self);
  log_queue_ack_backlog(self->queue, batch_size);
  stats_counter_add(self->owner->metrics.written_messages, batch_size);
  self->retries_on_error_counter = 0;
  self->batch_size -= batch_size;
}

void
log_threaded_dest_worker_drop_messages(LogThreadedDestWorker *self, gint batch_size)
{
  log_queue_ack_backlog(self->queue, batch_size);
  stats_counter_add(self->owner->metrics.dropped_messages, batch_size);
  self->retries_on_error_counter = 0;
  self->batch_size -= batch_size;
}

void
log_threaded_dest_worker_rewind_messages(LogThreadedDestWorker *self, gint batch_size)
{
  log_queue_rewind_backlog(self->queue, batch_size);
  self->rewound_batch_size = self->batch_size;
  self->batch_size -= batch_size;
}

static gchar *
_format_queue_persist_name(LogThreadedDestWorker *self)
{
  LogPipe *owner = &self->owner->super.super.super;

  if (self->worker_index == 0)
    {
      /* the first worker uses the legacy persist name, e.g.  to be able to
       * recover the queue previously used.  */
      return g_strdup(log_pipe_get_persist_name(owner));
    }
  else
    {
      return g_strdup_printf("%s.%d.queue",
                             log_pipe_get_persist_name(owner),
                             self->worker_index);
    }
}


static inline gboolean
_batch_timeout_expired(LogThreadedDestWorker *self)
{
  iv_validate_now();
  struct timespec now = iv_now;
  glong diff = timespec_diff_msec(&now, &self->last_flush_time);

  return (diff >= self->owner->batch_timeout);
}

static inline gboolean
_batch_idle_timeout_expired(LogThreadedDestWorker *self)
{
  if (self->owner->batch_idle_timeout <= 0)
    return FALSE;

  iv_validate_now();
  struct timespec now = iv_now;
  glong diff = timespec_diff_msec(&now, &self->last_msg_insert_time);

  return diff >= self->owner->batch_idle_timeout;
}

static inline gboolean
_batching_enabled(LogThreadedDestWorker *self)
{
  return self->owner->batch_timeout > 0 && self->owner->batch_lines > 1 && self->enable_batching;
}

static void
_stop_watches(LogThreadedDestWorker *self)
{
  if (iv_task_registered(&self->do_work))
    {
      iv_task_unregister(&self->do_work);
    }
  if (iv_timer_registered(&self->timer_reopen))
    {
      iv_timer_unregister(&self->timer_reopen);
    }
  if (iv_timer_registered(&self->timer_throttle))
    {
      iv_timer_unregister(&self->timer_throttle);
    }
  if (iv_timer_registered(&self->timer_flush))
    {
      iv_timer_unregister(&self->timer_flush);
    }
}

/* NOTE: runs in the worker thread in response to a wakeup event being
 * posted, which happens if a new element is added to our queue while we
 * were sleeping */
static void
_wakeup_event_callback(gpointer data)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) data;

  if (!iv_task_registered(&self->do_work))
    {
      iv_task_register(&self->do_work);
    }
}

/* NOTE: runs in the worker thread in response to the shutdown event being
 * posted.  The shutdown event is initiated by the mainloop when the
 * configuration is deinited */
static void
_shutdown_event_callback(gpointer data)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) data;

  log_queue_reset_parallel_push(self->queue);
  _stop_watches(self);
  iv_quit();
}

/* NOTE: runs in the worker thread */
static void
_suspend(LogThreadedDestWorker *self)
{
  self->suspended = TRUE;
}

/* NOTE: runs in the worker thread */
static void
_connect(LogThreadedDestWorker *self)
{
  if (!log_threaded_dest_worker_connect(self))
    {
      msg_debug("Error establishing connection to server",
                evt_tag_str("driver", self->owner->super.super.id),
                evt_tag_int("worker_index", self->worker_index),
                log_expr_node_location_tag(self->owner->super.super.super.expr_node));
      _suspend(self);
      _mark_unreachable(self, "connect-failed");
    }

  stats_counter_set(self->metrics.output_unreachable, !self->connected);
}

/* NOTE: runs in the worker thread */
static void
_disconnect(LogThreadedDestWorker *self)
{
  log_threaded_dest_worker_disconnect(self);
  if (_has_endpoint(self))
    log_dest_endpoint_reporter_disconnected(&self->endpoint_reporter);
}

/* NOTE: runs in the worker thread */
static void
_disconnect_and_suspend(LogThreadedDestWorker *self)
{
  _disconnect(self);
  _mark_unreachable(self, "delivery-failed");
  stats_counter_set(self->metrics.output_unreachable, !self->connected);
  _suspend(self);
}

/* Accepts the current batch including the current message by acking it back
 * to the source.
 *
 * NOTE: runs in the worker thread */
static void
_accept_batch(LogThreadedDestWorker *self)
{
  log_threaded_dest_worker_ack_messages(self, self->batch_size);
}

/* NOTE: runs in the worker thread */
static void
_drop_batch(LogThreadedDestWorker *self)
{
  log_threaded_dest_worker_drop_messages(self, self->batch_size);
}

/* NOTE: runs in the worker thread */
static void
_rewind_batch(LogThreadedDestWorker *self)
{
  stats_counter_inc(self->owner->metrics.output_event_retries);
  log_threaded_dest_worker_rewind_messages(self, self->batch_size);
}

static void
_process_result_drop(LogThreadedDestWorker *self)
{
  msg_error("Message(s) dropped while sending message to destination",
            evt_tag_str("driver", self->owner->super.super.id),
            evt_tag_int("worker_index", self->worker_index),
            evt_tag_int("time_reopen", self->time_reopen),
            evt_tag_int("batch_size", self->batch_size));

  _drop_batch(self);
  _disconnect_and_suspend(self);
}

static void
_process_result_error(LogThreadedDestWorker *self)
{
  self->retries_on_error_counter++;

  if (self->retries_on_error_counter >= self->owner->retries_on_error_max)
    {
      msg_error("Multiple failures while sending message(s) to destination, message(s) dropped",
                evt_tag_str("driver", self->owner->super.super.id),
                log_expr_node_location_tag(self->owner->super.super.super.expr_node),
                evt_tag_int("worker_index", self->worker_index),
                evt_tag_int("retries", self->retries_on_error_counter),
                evt_tag_int("batch_size", self->batch_size));

      _drop_batch(self);
    }
  else
    {
      msg_error("Error occurred while trying to send a message, trying again",
                evt_tag_str("driver", self->owner->super.super.id),
                log_expr_node_location_tag(self->owner->super.super.super.expr_node),
                evt_tag_int("worker_index", self->worker_index),
                evt_tag_int("retries", self->retries_on_error_counter),
                evt_tag_int("time_reopen", self->time_reopen),
                evt_tag_int("batch_size", self->batch_size));
      _rewind_batch(self);
      _disconnect_and_suspend(self);
    }
}

static void
_process_result_not_connected(LogThreadedDestWorker *self)
{
  msg_info("Server disconnected while preparing messages for sending, trying again",
           evt_tag_str("driver", self->owner->super.super.id),
           log_expr_node_location_tag(self->owner->super.super.super.expr_node),
           evt_tag_int("worker_index", self->worker_index),
           evt_tag_int("time_reopen", self->time_reopen),
           evt_tag_int("batch_size", self->batch_size));
  self->retries_counter = 0;
  _rewind_batch(self);
  _disconnect_and_suspend(self);
}

static void
_process_result_success(LogThreadedDestWorker *self)
{
  _accept_batch(self);
}

static void
_process_result_queued(LogThreadedDestWorker *self)
{
  self->enable_batching = TRUE;
}

static void
_process_result_retry(LogThreadedDestWorker *self)
{
  self->retries_counter++;
  if (self->retries_counter >= self->owner->retries_max)
    _process_result_not_connected(self);
  else
    _rewind_batch(self);
}

static void
_process_result(LogThreadedDestWorker *self, gint result)
{
  switch (result)
    {
    case LTR_DROP:
      _process_result_drop(self);
      break;

    case LTR_ERROR:
      _process_result_error(self);
      break;

    case LTR_NOT_CONNECTED:
      _process_result_not_connected(self);
      break;

    case LTR_EXPLICIT_ACK_MGMT:
      /* we require the instance to use explicit calls to ack_messages/rewind_messages */
      break;

    case LTR_SUCCESS:
      _process_result_success(self);
      break;

    case LTR_QUEUED:
      _process_result_queued(self);
      break;

    case LTR_RETRY:
      _process_result_retry(self);
      break;

    default:
      break;
    }

}

static LogThreadedResult
_perform_flush(LogThreadedDestWorker *self)
{
  LogThreadedResult result = LTR_SUCCESS;
  /* NOTE: earlier we had a condition on only calling flush() if batch_size
   * is non-zero.  This was removed, as the language bindings that were done
   * _before_ the batching support in LogThreadedDestDriver relies on
   * flush() being called always, even if LTR_SUCCESS is
   * returned, in which case batch_size is already zero at this point.
   */
  if (!self->suspended)
    {
      msg_trace("Flushing batch",
                evt_tag_str("driver", self->owner->super.super.id),
                evt_tag_int("worker_index", self->worker_index),
                evt_tag_int("batch_size", self->batch_size));

      result = log_threaded_dest_worker_flush(self, LTF_FLUSH_NORMAL);
      _process_result(self, result);
    }

  iv_invalidate_now();
  return result;
}

static inline gboolean
_flush_on_worker_partition_key_change_enabled(LogThreadedDestWorker *self)
{
  return self->owner->flush_on_key_change && self->owner->worker_partition_key;
}

static inline gboolean
_should_flush_due_to_partition_key_change(LogThreadedDestWorker *self, LogMessage *msg)
{
  GString *buffer = scratch_buffers_alloc();

  LogTemplateEvalOptions options = DEFAULT_TEMPLATE_EVAL_OPTIONS;
  log_template_format(self->owner->worker_partition_key, msg, &options, buffer);

  gboolean should_flush = self->batch_size != 0 && strcmp(self->partitioning.last_key->str, buffer->str) != 0;

  g_string_assign(self->partitioning.last_key, buffer->str);

  return should_flush;
}

/* NOTE: runs in the worker thread, whenever items on our queue are
 * available. It iterates all elements on the queue, however will terminate
 * if the mainloop requests that we exit. */
static void
_perform_inserts(LogThreadedDestWorker *self)
{
  LogThreadedResult result;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  if (self->batch_size == 0)
    {
      /* first message in the batch sets the last_flush_time, so we
       * won't expedite the flush even if the previous one was a long
       * time ago */

      iv_validate_now();
      self->last_flush_time = iv_now;
    }

  while (G_LIKELY(!self->owner->under_termination) && !self->suspended)
    {
      ScratchBuffersMarker mark;
      scratch_buffers_mark(&mark);

      if (G_UNLIKELY(_flush_on_worker_partition_key_change_enabled(self)))
        {
          LogMessage *msg = log_queue_peek_head(self->queue);
          if (!msg)
            {
              scratch_buffers_reclaim_marked(mark);
              break;
            }

          gboolean flush_needed = _should_flush_due_to_partition_key_change(self, msg);
          log_msg_unref(msg);
          if (flush_needed)
            {
              gboolean flush_result = _perform_flush(self);
              if (flush_result != LTR_SUCCESS && flush_result != LTR_EXPLICIT_ACK_MGMT)
                goto flush_error;
            }
        }

      LogMessage *msg = log_queue_pop_head(self->queue, &path_options);
      if (!msg)
        {
          scratch_buffers_reclaim_marked(mark);
          break;
        }

      msg_set_context(msg);

      self->batch_size++;
      result = log_threaded_dest_worker_insert(self, msg);

      iv_validate_now();
      self->last_msg_insert_time = iv_now;

      _process_result(self, result);

      if (self->enable_batching && self->batch_size >= self->owner->batch_lines)
        _perform_flush(self);

      log_msg_unref(msg);
      msg_set_context(NULL);

flush_error:
      scratch_buffers_reclaim_marked(mark);
      if (self->rewound_batch_size)
        {
          self->rewound_batch_size--;
          if (self->rewound_batch_size == 0)
            break;
        }

      iv_invalidate_now();
    }
  self->rewound_batch_size = 0;
}

/* this callback is invoked by LogQueue and is registered using
 * log_queue_check_items().  This only gets registered if at that point
 * we've decided to wait for the queue, e.g.  the work_task is not running.
 *
 * This callback is invoked from the source thread, e.g.  it is not safe to
 * do anything, but ensure that our thread is woken up in response.
 */
static void
_message_became_available_callback(gpointer user_data)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) user_data;

  if (!self->owner->under_termination)
    iv_event_post(&self->wake_up_event);
}

static void
_schedule_restart_on_suspend_timeout(LogThreadedDestWorker *self)
{
  iv_validate_now();
  self->timer_reopen.expires  = iv_now;
  self->timer_reopen.expires.tv_sec += self->time_reopen;
  iv_timer_register(&self->timer_reopen);
}

static void
_schedule_restart_on_batch_timeout(LogThreadedDestWorker *self)
{
  struct timespec restart_after = self->last_flush_time;
  timespec_add_msec(&restart_after, self->owner->batch_timeout);

  if (self->owner->batch_idle_timeout > 0)
    {
      struct timespec batch_idle_timeout = self->last_msg_insert_time;
      timespec_add_msec(&batch_idle_timeout, self->owner->batch_idle_timeout);

      if (timespec_diff_msec(&batch_idle_timeout, &restart_after) < 0)
        restart_after = batch_idle_timeout;
    }


  self->timer_flush.expires = restart_after;
  iv_timer_register(&self->timer_flush);
}

static void
_schedule_restart(LogThreadedDestWorker *self)
{
  if (self->suspended)
    _schedule_restart_on_suspend_timeout(self);
  else
    iv_task_register(&self->do_work);
}

static void
_schedule_restart_on_next_flush(LogThreadedDestWorker *self)
{
  if (self->suspended)
    _schedule_restart_on_suspend_timeout(self);
  else if (self->owner->batch_idle_timeout > 0 && !_batch_idle_timeout_expired(self))
    _schedule_restart_on_batch_timeout(self);
  else if (_batching_enabled(self) && !_batch_timeout_expired(self))
    _schedule_restart_on_batch_timeout(self);
  else
    iv_task_register(&self->do_work);
}

static void
_schedule_restart_on_throttle_timeout(LogThreadedDestWorker *self, gint timeout_msec)
{
  iv_validate_now();
  self->timer_throttle.expires = iv_now;
  timespec_add_msec(&self->timer_throttle.expires, timeout_msec);
  iv_timer_register(&self->timer_throttle);
}

static void
_perform_work(gpointer data)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) data;
  gint timeout_msec = 0;

  self->suspended = FALSE;
  main_loop_worker_run_gc();
  _stop_watches(self);

  if (!self->connected)
    {
      /* try to connect and come back if successful, would be suspended otherwise. */
      _connect(self);
      _schedule_restart(self);
    }
  else if (log_queue_check_items(self->queue, &timeout_msec,
                                 _message_became_available_callback,
                                 self, NULL))
    {

      msg_trace("Message(s) available in queue, starting inserts",
                evt_tag_str("driver", self->owner->super.super.id),
                evt_tag_int("worker_index", self->worker_index));

      /* Something is in the queue, buffer them up and flush (if needed) */
      _perform_inserts(self);

      if (!_batching_enabled(self))
        _perform_flush(self);
      else if (_batch_timeout_expired(self) || _batch_idle_timeout_expired(self))
        {
          stats_counter_inc(self->owner->metrics.batch_timedout);
          _perform_flush(self);
        }

      _schedule_restart(self);
    }
  else if (self->batch_size > 0)
    {
      /* nothing in the queue, but there are pending elements in the buffer
       * (e.g.  batch size != 0).  perform a round of flushing.  We might
       * get back here, as the flush() routine doesn't have to flush
       * everything.  We are awoken either by the
       * _message_became_available_callback() or if the next flush time has
       * arrived.  */

      gboolean should_flush = FALSE;
      if (!_batching_enabled(self))
        should_flush = TRUE;
      else if (_batch_timeout_expired(self) || _batch_idle_timeout_expired(self))
        {
          stats_counter_inc(self->owner->metrics.batch_timedout);
          should_flush = TRUE;
        }

      msg_trace("Queue empty, flushing previously buffered data if needed",
                evt_tag_str("should_flush", should_flush ? "YES" : "NO"),
                evt_tag_str("driver", self->owner->super.super.id),
                evt_tag_int("worker_index", self->worker_index),
                evt_tag_int("batch_size", self->batch_size));

      if (should_flush)
        _perform_flush(self);
      _schedule_restart_on_next_flush(self);
    }
  else if (timeout_msec != 0)
    {
      /* We probably have some items in the queue, but timeout_msec is set,
       * indicating a throttle being active.
       * _message_became_available_callback() is not set up in this case.
       * we need to wake up after timeout_msec time.
       *
       * We are processing throttle delays _after_ we finished flushing, as
       * items in the queue were already accepted by throttling, so they can
       * be flushed.
       */
      msg_trace("Delaying output due to throttling",
                evt_tag_int("timeout_msec", timeout_msec),
                evt_tag_str("driver", self->owner->super.super.id),
                evt_tag_int("worker_index", self->worker_index));

      _schedule_restart_on_throttle_timeout(self, timeout_msec);

    }
  else
    {
      /* nothing queued, buffered or throttled: a worker left unreachable
       * by a dropped batch can only probe with new messages */
      _mark_reachable(self);

      /* NOTE: at this point we are not doing anything but keep the
       * parallel_push callback alive, which will call
       * _message_became_available_callback(), which in turn wakes us up by
       * posting an event which causes this function to be run again
       *
       * NOTE/2: the parallel_push callback may need to be cancelled if we
       * need to exit.  That happens in the shutdown_event_callback(), or
       * here in this very function, as log_queue_check_items() will cancel
       * outstanding parallel push callbacks automatically.
       */
    }
}

void
log_threaded_dest_worker_wakeup_when_suspended(LogThreadedDestWorker *self)
{
  if (self->suspended)
    _perform_work(self);
}

static void
_flush_timer_cb(gpointer data)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) data;
  msg_trace("Flush timer expired",
            evt_tag_str("driver", self->owner->super.super.id),
            evt_tag_int("worker_index", self->worker_index),
            evt_tag_int("batch_size", self->batch_size));
  _perform_work(data);
}

/* these are events of the _worker_ thread and are not registered to the
 * actual main thread.  We basically run our workload in the handler of the
 * do_work task, which might be invoked in a number of ways.
 *
 * Basic states:
 *   1) disconnected state: _perform_work() will try to connect periodically
 *      using the suspend() mechanism, which uses a timer to get up periodically.
 *
 *   2) once connected:
 *      - if messages are already on the queue: flush them
 *
 *      - if no messages are on the queue: schedule
 *        _message_became_available_callback() to be called by the LogQueue.
 *
 *      - if there's an error, disconnect go back to the #1 state above.
 *
 */
static void
_init_watches(LogThreadedDestWorker *self)
{
  IV_EVENT_INIT(&self->wake_up_event);
  self->wake_up_event.cookie = self;
  self->wake_up_event.handler = _wakeup_event_callback;

  IV_EVENT_INIT(&self->shutdown_event);
  self->shutdown_event.cookie = self;
  self->shutdown_event.handler = _shutdown_event_callback;

  IV_TIMER_INIT(&self->timer_reopen);
  self->timer_reopen.cookie = self;
  self->timer_reopen.handler = _perform_work;

  IV_TIMER_INIT(&self->timer_throttle);
  self->timer_throttle.cookie = self;
  self->timer_throttle.handler = _perform_work;

  IV_TIMER_INIT(&self->timer_flush);
  self->timer_flush.cookie = self;
  self->timer_flush.handler = _flush_timer_cb;

  IV_TASK_INIT(&self->do_work);
  self->do_work.cookie = self;
  self->do_work.handler = _perform_work;
}

static void
_perform_final_flush(LogThreadedDestWorker *self)
{
  GlobalConfig *cfg = log_pipe_get_config(&self->owner->super.super.super);
  LogThreadedResult result;
  LogThreadedFlushMode mode = LTF_FLUSH_NORMAL;

  if (!cfg_is_shutting_down(cfg))
    mode = LTF_FLUSH_EXPEDITE;

  result = log_threaded_dest_worker_flush(self, mode);
  _process_result(self, result);
  log_queue_rewind_backlog_all(self->queue);
}

/* NOTE: may run in any thread, see log_dest_endpoint_reporter_subscribe().
 * Another worker or driver reached our endpoint (or it was enabled using
 * syslog-ng-ctl): retry now instead of waiting for time-reopen(), the
 * wakeup runs _perform_work(), which reconnects. */
static void
_endpoint_became_reachable(gpointer user_data)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) user_data;

  iv_event_post(&self->wake_up_event);
}

static gboolean
_worker_thread_init(MainLoopThreadedWorker *s)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) s->data;

  iv_event_register(&self->wake_up_event);
  iv_event_register(&self->shutdown_event);
  if (_has_endpoint(self))
    log_dest_endpoint_reporter_subscribe(&self->endpoint_reporter, _endpoint_became_reachable, self);

  /* hand the messages the worker drops back to their allocating threads */
  log_msg_free_queue_thread_start();

  g_mutex_lock(&self->owner->wake_up_lock);
  self->wake_up_event_ready = TRUE;
  g_mutex_unlock(&self->owner->wake_up_lock);

  return log_threaded_dest_worker_init(self);
}

static void
_worker_thread_deinit(MainLoopThreadedWorker *s)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) s->data;

  log_threaded_dest_worker_deinit(self);
  log_msg_free_queue_thread_stop();

  if (_has_endpoint(self))
    log_dest_endpoint_reporter_unsubscribe(&self->endpoint_reporter);

  g_mutex_lock(&self->owner->wake_up_lock);
  self->wake_up_event_ready = FALSE;
  g_mutex_unlock(&self->owner->wake_up_lock);

  iv_event_unregister(&self->wake_up_event);
  iv_event_unregister(&self->shutdown_event);
}

void
log_threaded_dest_driver_wake_up_workers(LogThreadedDestDriver *self)
{
  g_mutex_lock(&self->wake_up_lock);
  for (gint i = 0; i < self->created_workers; i++)
    {
      LogThreadedDestWorker *dw = self->workers[i];

      if (dw->wake_up_event_ready)
        iv_event_post(&dw->wake_up_event);
    }
  g_mutex_unlock(&self->wake_up_lock);
}

static void
_worker_thread(MainLoopThreadedWorker *s)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) s->data;

  msg_debug("Dedicated worker thread started",
            evt_tag_int("worker_index", self->worker_index),
            evt_tag_str("driver", self->owner->super.super.id),
            log_expr_node_location_tag(self->owner->super.super.super.expr_node));

  /* if we have anything on the backlog, that was a partial, potentially
   * not-flushed batch.  Rewind it, so we start with that */

  log_queue_rewind_backlog_all(self->queue);

  _schedule_restart(self);
  iv_main();

  _perform_final_flush(self);

  _disconnect(self);

  msg_debug("Dedicated worker thread finished",
            evt_tag_int("worker_index", self->worker_index),
            evt_tag_str("driver", self->owner->super.super.id),
            log_expr_node_location_tag(self->owner->super.super.super.expr_node));

}

static void
_request_worker_exit(MainLoopThreadedWorker *s)
{
  LogThreadedDestWorker *self = (LogThreadedDestWorker *) s->data;

  msg_debug("Shutting down dedicated worker thread",
            evt_tag_int("worker_index", self->worker_index),
            evt_tag_str("driver", self->owner->super.super.id),
            log_expr_node_location_tag(self->owner->super.super.super.expr_node));
  self->owner->under_termination = TRUE;
  iv_event_post(&self->shutdown_event);
}

static gboolean
log_threaded_dest_worker_start(LogThreadedDestWorker *self)
{
  msg_debug("Starting dedicated worker thread",
            evt_tag_int("worker_index", self->worker_index),
            evt_tag_str("driver", self->owner->super.super.id),
            log_expr_node_location_tag(self->owner->super.super.super.expr_node));

  return main_loop_threaded_worker_start(&self->thread);
}

static void
_format_stats_key(LogThreadedDestDriver *self, StatsClusterKeyBuilder *kb)
{
  if (self->format_stats_key)
    self->format_stats_key(self, kb);
}

static const gchar *
_format_legacy_stats_instance(LogThreadedDestDriver *self, StatsClusterKeyBuilder *kb)
{
  const gchar *legacy_stats_instance = self->format_stats_key(self, kb);
  if (legacy_stats_instance)
    return legacy_stats_instance;

  static gchar stats_instance[1024];
  stats_cluster_key_builder_format_legacy_stats_instance(kb, stats_instance, sizeof(stats_instance));
  return stats_instance;
}

static void
_init_worker_sck_builder(LogThreadedDestWorker *self, StatsClusterKeyBuilder *builder)
{
  stats_cluster_key_builder_add_label(builder, stats_cluster_label("id", self->owner->super.super.id ? : ""));
  _format_stats_key(self->owner, builder);

  gchar worker_index_str[8];
  g_snprintf(worker_index_str, sizeof(worker_index_str), "%d", self->worker_index);
  stats_cluster_key_builder_add_label(builder, stats_cluster_label("worker", worker_index_str));
}

static gboolean
_acquire_worker_queue(LogThreadedDestWorker *self, gint stats_level, StatsClusterKeyBuilder *driver_sck_builder)
{
  gchar *persist_name = _format_queue_persist_name(self);
  StatsClusterKeyBuilder *queue_sck_builder = stats_cluster_key_builder_new();
  _init_worker_sck_builder(self, queue_sck_builder);

  self->queue = log_dest_driver_acquire_queue(&self->owner->super, persist_name, stats_level, driver_sck_builder,
                                              queue_sck_builder);

  stats_cluster_key_builder_free(queue_sck_builder);
  g_free(persist_name);

  if (!self->queue)
    return FALSE;

  return TRUE;
}

static void
_register_worker_stats(LogThreadedDestWorker *self)
{
  gint level = log_pipe_is_internal(&self->owner->super.super.super) ? STATS_LEVEL3 : STATS_LEVEL1;

  StatsClusterKeyBuilder *kb = stats_cluster_key_builder_new();
  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_add_label(kb, stats_cluster_label("id", self->owner->super.super.id ? : ""));
    _format_stats_key(self->owner, kb);

    stats_cluster_key_builder_set_name(kb, METRIC(output_event_bytes_total));
    self->metrics.output_event_bytes_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  _init_worker_sck_builder(self, kb);
  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_unreachable));
    self->metrics.output_unreachable_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_byte_counter_init(&self->metrics.written_bytes, self->metrics.output_event_bytes_key, level, SBCP_KIB);
  stats_lock();
  {
    stats_register_counter(level, self->metrics.output_unreachable_key, SC_TYPE_SINGLE_VALUE,
                           &self->metrics.output_unreachable);
  }
  stats_unlock();

  stats_cluster_key_builder_free(kb);
}

static void
_unregister_worker_stats(LogThreadedDestWorker *self)
{
  stats_byte_counter_deinit(&self->metrics.written_bytes, self->metrics.output_event_bytes_key);

  stats_lock();
  {
    stats_unregister_counter(self->metrics.output_unreachable_key, SC_TYPE_SINGLE_VALUE,
                             &self->metrics.output_unreachable);
  }
  stats_unlock();

  stats_cluster_key_free(self->metrics.output_event_bytes_key);
  stats_cluster_key_free(self->metrics.output_unreachable_key);
}

gboolean
log_threaded_dest_worker_init_method(LogThreadedDestWorker *self)
{
  if (self->time_reopen == -1)
    self->time_reopen = self->owner->time_reopen;

  if (self->owner->flush_on_key_change)
    self->partitioning.last_key = g_string_sized_new(128);

  return TRUE;
}

void
log_threaded_dest_worker_deinit_method(LogThreadedDestWorker *self)
{
  if (self->partitioning.last_key)
    g_string_free(self->partitioning.last_key, TRUE);
}

void
log_threaded_dest_worker_free_method(LogThreadedDestWorker *self)
{
  LogDestEndpoint *endpoint = self->endpoint_reporter.endpoint;

  log_dest_endpoint_reporter_deinit(&self->endpoint_reporter);
  log_dest_driver_release_endpoint(&self->owner->super, endpoint);
  _unregister_worker_stats(self);

  main_loop_threaded_worker_clear(&self->thread);
}

void
log_threaded_dest_worker_init_instance(LogThreadedDestWorker *self, LogThreadedDestDriver *owner, gint worker_index)
{
  main_loop_threaded_worker_init(&self->thread, MLW_THREADED_OUTPUT_WORKER, self);
  self->thread.thread_init = _worker_thread_init;
  self->thread.thread_deinit = _worker_thread_deinit;
  self->thread.run = _worker_thread;
  self->thread.request_exit = _request_worker_exit;
  self->worker_index = worker_index;
  self->init = log_threaded_dest_worker_init_method;
  self->deinit = log_threaded_dest_worker_deinit_method;
  self->free_fn = log_threaded_dest_worker_free_method;
  self->owner = owner;
  self->time_reopen = -1;

  self->partitioning.last_key = NULL;

  _init_watches(self);

  /* cannot be moved to the thread's init() as neither StatsByteCounter nor format_stats_key() is thread-safe */
  _register_worker_stats(self);
}

/* @endpoint is the endpoint the worker connects to, acquired using
 * log_dest_driver_acquire_endpoint() of the owner, the worker releases it
 * when freed.  Must be called before the worker is started, typically from
 * the driver's worker constructor. */
void
log_threaded_dest_worker_set_endpoint(LogThreadedDestWorker *self, LogDestEndpoint *endpoint)
{
  g_assert(!_has_endpoint(self));
  log_dest_endpoint_reporter_init(&self->endpoint_reporter, endpoint);

  gchar *name = g_strdup_printf("%s#%d", self->owner->super.super.id, self->worker_index);
  log_dest_endpoint_reporter_set_name(&self->endpoint_reporter, name);
  g_free(name);
}

void
log_threaded_dest_worker_free(LogThreadedDestWorker *self)
{
  if (self->free_fn)
    self->free_fn(self);
  g_free(self);
}

/* LogThreadedDestDriver */

void
log_threaded_dest_driver_set_num_workers(LogDriver *s, gint num_workers)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->num_workers = num_workers;
}

void
log_threaded_dest_driver_set_worker_partition_key_ref(LogDriver *s, LogTemplate *key)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  log_template_unref(self->worker_partition_key);
  self->worker_partition_key = key;
}

void
log_threaded_dest_driver_set_worker_partition_buckets_ref(LogDriver *s, LogTemplate *buckets)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  log_template_unref(self->worker_partition_buckets);
  self->worker_partition_buckets = buckets;
}

void
log_threaded_dest_driver_set_flush_on_worker_key_change(LogDriver *s, gboolean f)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  self->flush_on_key_change = f;
}

/* compatibility bridge between LogThreadedDestWorker */

static gboolean
_compat_init(LogThreadedDestWorker *self)
{
  if (!log_threaded_dest_worker_init_method(self))
    return FALSE;

  /* NOTE: driver level thread_init() didn't have a gboolean return */
  if (self->owner->worker.thread_init)
    self->owner->worker.thread_init(self->owner);
  return TRUE;
}

static void
_compat_deinit(LogThreadedDestWorker *self)
{
  if (self->owner->worker.thread_deinit)
    self->owner->worker.thread_deinit(self->owner);
  log_threaded_dest_worker_deinit_method(self);
}

static gboolean
_compat_connect(LogThreadedDestWorker *self)
{
  if (self->owner->worker.connect)
    return self->owner->worker.connect(self->owner);
  return TRUE;
}

static void
_compat_disconnect(LogThreadedDestWorker *self)
{
  if (self->owner->worker.disconnect)
    self->owner->worker.disconnect(self->owner);
}

static LogThreadedResult
_compat_insert(LogThreadedDestWorker *self, LogMessage *msg)
{
  return self->owner->worker.insert(self->owner, msg);
}

static LogThreadedResult
_compat_flush(LogThreadedDestWorker *self, LogThreadedFlushMode mode)
{
  if (self->owner->worker.flush)
    return self->owner->worker.flush(self->owner);
  return LTR_SUCCESS;
}

static gboolean
_is_worker_compat_mode(LogThreadedDestDriver *self)
{
  return !self->worker.construct;
}

static LogThreadedDestWorker *
_init_compat_worker(LogThreadedDestDriver *self)
{
  LogThreadedDestWorker *worker = &self->worker.instance;
  log_threaded_dest_worker_init_instance(worker, self, 0);
  worker->init = _compat_init;
  worker->deinit = _compat_deinit;
  worker->connect = _compat_connect;
  worker->disconnect = _compat_disconnect;
  worker->insert = _compat_insert;
  worker->flush = _compat_flush;

  return worker;
}

static LogThreadedDestWorker *
_construct_worker(LogThreadedDestDriver *self, gint worker_index)
{
  if (_is_worker_compat_mode(self))
    {
      /* kick in the compat layer, this case self->worker.instance is the
       * single worker we have and all Worker related state is in the
       * (derived) Driver class. */

      return _init_compat_worker(self);
    }

  return self->worker.construct(self, worker_index);
}


void
log_threaded_dest_driver_set_max_retries_on_error(LogDriver *s, gint max_retries)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *)s;

  self->retries_on_error_max = max_retries;
}

static const gchar *
_eval_buckets(LogThreadedDestDriver *self, LogTemplateEvalOptions *options, LogMessage *msg, gssize *len)
{
  if (log_template_is_trivial(self->worker_partition_buckets))
    return log_template_get_trivial_value(self->worker_partition_buckets, msg, len);

  GString *r = scratch_buffers_alloc();
  log_template_format(self->worker_partition_buckets, msg, options, r);
  return r->str;
}

static inline gint
_calculate_partition_key_bucket(LogThreadedDestDriver *self, LogMessage *msg, LogTemplateEvalOptions *options)
{
  gint buckets = 0;
  gint bucket = 0;

  gssize buckets_len;
  const gchar *buckets_string = _eval_buckets(self, options, msg, &buckets_len);

  if (buckets_len > 0)
    {
      const gchar *p = buckets_string;
      gint p_len = buckets_len;

      if (!scan_positive_int(&p, &p_len, p_len, &buckets))
        {
          msg_warning_once("WARNING: value for worker-partition-buckets() is not an integer, partition bucketing is disabled",
                           evt_tag_str("value", buckets_string));
          buckets = 0;
        }
    }

  if (buckets > 0)
    {
      bucket = (gint64) msg->timestamps[LM_TS_RECVD].ut_usec * buckets / 1000000LL;
    }

  return bucket;
}

static inline gdouble
_get_time_diff_sec(const struct timespec *last_update, const struct timespec *now)
{
  gint64 diff = 0;
  if (last_update->tv_sec != 0)
    diff = timespec_diff_nsec(now, last_update);

  return (gdouble) diff / 1e9;
}

static inline gdouble
_apply_exp_decay(gdouble dt, gdouble *value)
{
  static gdouble log0_5 = 0;
  if ((gint) log0_5 == 0)
    log0_5 = log(0.5);

  gdouble decay = exp(log0_5 * dt / (gdouble) PARTITION_STATS_HALFLIFE);
  *value *= decay;

  return decay;
}

static inline void
_apply_instant_rate(gint sample, gdouble dt, gdouble decay, gdouble *result)
{
  if (dt > 0)
    *result += sample/dt * (1.0 - decay);
}

static inline gdouble
_get_partition_rate_ratio(gdouble partition_rate, gdouble total_rate)
{
  return total_rate > 0.0 ? MIN(1.0, partition_rate / total_rate) : 0.0;
}

/* partition_stats_lock must be held when calling this method */
static inline gboolean
_is_worker_partition_rescale_due(LogThreadedDestDriver *self, const struct timespec *now)
{
  if (self->partition_stats.last_rescale.tv_sec == 0)
    return TRUE;

  gint64 diff = timespec_diff_usec(now, &self->partition_stats.last_rescale);
  return diff >= PARTITION_RESCALE_INTERVAL * 1000000;
}

/* partition_stats_lock must be held when calling this method */
static inline gboolean
_remove_if_partition_expired(Partition *p, GHashTableIter *iter, const struct timespec *now)
{
  gint64 diff = 0;
  if (p->last_update.tv_sec != 0)
    diff = timespec_diff_usec(now, &p->last_update);

  if (diff >= PARTITION_EXPIRATION_INTERVAL * 1000000)
    {
      g_hash_table_iter_remove(iter);
      return TRUE;
    }

  return FALSE;
}

/* partition_stats_lock must be held when calling this method */
static inline gdouble
_get_total_rate_and_update_partition_stats(LogThreadedDestDriver *self, Partition *current_partition,
                                           const struct timespec *now)
{
  gdouble total_rate = 0;

  GHashTableIter iter;
  gpointer k, v;
  g_hash_table_iter_init(&iter, self->partition_stats.partitions);
  while (g_hash_table_iter_next(&iter, &k, &v))
    {
      Partition *p = v;

      if (p != current_partition && _remove_if_partition_expired(p, &iter, now))
        continue;

      /* update all the other partitions' rate */
      if (p != current_partition)
        {
          gdouble dt = _get_time_diff_sec(&p->last_update, now);
          _apply_exp_decay(dt, &p->rate);
        }

      total_rate += p->rate;
    }

  return total_rate;
}

/* partition_stats_lock must be held when calling this method */
static inline void
_rescale_worker_partitions(LogThreadedDestDriver *self, Partition *current_partition, const struct timespec *now)
{
  gdouble total_rate = _get_total_rate_and_update_partition_stats(self, current_partition, now);
  gint num_workers = self->num_workers;
  gint workers_used = 0;

  /* reserve WFO number of workers for minuscule partitions */
  gint free_workers = MAX(1, num_workers - self->worker_partition_autoscaling_wfo);

  /*
   * We need to round down the fractional part of the workers assigned to one partition,
   * so we do not exceed the total number of workers available.
   * We can store the unused fractional part though and carry it over to the next partition.
   */
  gdouble fractional_worker_carryover = 0.0;

  gint current_worker_idx = 0;
  g_ptr_array_set_size(self->partition_stats.orphans, 0);

  Partition *part;
  GHashTableIter iter;
  gpointer k, v;
  g_hash_table_iter_init(&iter, self->partition_stats.partitions);
  while (g_hash_table_iter_next(&iter, &k, &v))
    {
      part = v;

      part->worker_idx = current_worker_idx;

      gdouble partition_ratio = _get_partition_rate_ratio(part->rate, total_rate);
      gdouble partition_workers = partition_ratio * free_workers + fractional_worker_carryover;
      part->num_of_workers = (gint) (0 + floor(partition_workers));
      fractional_worker_carryover = partition_workers - part->num_of_workers;
      workers_used += part->num_of_workers;

      if (part->num_of_workers <= 0)
        g_ptr_array_add(self->partition_stats.orphans, part);

      current_worker_idx = (current_worker_idx + part->num_of_workers) % num_workers;
    }

  gdouble remaining_workers = num_workers - workers_used;

  for (gint i = 0; i < self->partition_stats.orphans->len; ++i)
    {
      Partition *p = g_ptr_array_index(self->partition_stats.orphans, i);
      p->worker_idx = current_worker_idx;
      p->num_of_workers = (gint) MAX(1.0, remaining_workers / self->partition_stats.orphans->len);

      remaining_workers -= p->num_of_workers;

      if (remaining_workers >= 1)
        current_worker_idx = (current_worker_idx + p->num_of_workers) % num_workers;
    }

  g_ptr_array_set_size(self->partition_stats.orphans, 0);

  self->partition_stats.last_rescale = *now;

  stats_counter_set(self->metrics.active_partitions, g_hash_table_size(self->partition_stats.partitions));
}

/* partition_stats_lock must be held when calling this method */
static inline void
_update_partition_stats(LogThreadedDestDriver *self, Partition *partition, const struct timespec *now)
{
  const gint num_of_messages = 1;

  gdouble partition_dt = _get_time_diff_sec(&partition->last_update, now);

  /* first message should be considered too */
  if (partition_dt <= 0)
    partition_dt = 1;

  /* exponentially weighted moving average */
  gdouble partition_decay = _apply_exp_decay(partition_dt, &partition->rate);
  _apply_instant_rate(num_of_messages, partition_dt, partition_decay, &partition->rate);

  partition->last_update = *now;
}

static inline guint
_autoscale_partition(LogThreadedDestDriver *self, const gchar *partition_key, LogMessage *msg)
{
  g_mutex_lock(&self->partition_stats_lock);

  Partition *partition;
  gboolean new_partition = FALSE;
  if (!g_hash_table_lookup_extended(self->partition_stats.partitions, partition_key,
                                    NULL, (gpointer *) &partition))
    {
      partition = g_new0(Partition, 1);
      g_hash_table_insert(self->partition_stats.partitions, g_strdup(partition_key), partition);
      new_partition = TRUE;
    }

  struct timespec now = {0};
  clock_gettime(CLOCK_MONOTONIC, &now);

  _update_partition_stats(self, partition, &now);

  if (new_partition || _is_worker_partition_rescale_due(self, &now))
    _rescale_worker_partitions(self, partition, &now);

  guint selected_worker;
  if (partition->num_of_workers == 1)
    {
      selected_worker = partition->worker_idx;
    }
  else
    {
      guint spread = (gint64) msg->timestamps[LM_TS_RECVD].ut_usec * partition->num_of_workers / 1000000LL;
      selected_worker = (partition->worker_idx + spread) % self->num_workers;
    }

  g_mutex_unlock(&self->partition_stats_lock);
  return selected_worker;
}

static guint
_partition_to_worker_index(LogThreadedDestDriver *self, LogMessage *msg)
{
  LogTemplateEvalOptions options = DEFAULT_TEMPLATE_EVAL_OPTIONS;

  const gchar *pkey = log_template_format_tmpbuf(self->worker_partition_key, msg, &options, NULL);

  if (self->worker_partition_autoscaling)
    return _autoscale_partition(self, pkey, msg);

  guint partition_hash = g_str_hash(pkey);

  gint bucket = 0;
  if (self->worker_partition_buckets)
    bucket = _calculate_partition_key_bucket(self, msg, &options);

  return (partition_hash + bucket) % self->num_workers;
}

static guint
_round_robin_to_worker_index(LogThreadedDestDriver *self)
{
  guint worker_index = self->last_worker;
  self->last_worker = (self->last_worker + 1) % self->num_workers;
  return worker_index;
}

static LogThreadedDestWorker *
_round_robin_to_reachable_worker(LogThreadedDestDriver *self)
{
  for (gint i = 0; i < self->num_workers; i++)
    {
      LogThreadedDestWorker *dw = self->workers[_round_robin_to_worker_index(self)];

      if (_is_reachable(dw))
        return dw;
    }
  return NULL;
}

/* With @reachable_only, returns NULL if the message has no reachable
 * worker: a partitioned message is bound to its worker (moving it would
 * break the per-key ordering), others may go to any reachable one. */
static LogThreadedDestWorker *
_lookup_worker(LogThreadedDestDriver *self, LogMessage *msg, gboolean reachable_only)
{
  if (self->worker_partition_key)
    {
      LogThreadedDestWorker *dw = self->workers[_partition_to_worker_index(self, msg)];

      if (reachable_only && !_is_reachable(dw))
        return NULL;
      return dw;
    }

  if (reachable_only)
    return _round_robin_to_reachable_worker(self);

  return self->workers[_round_robin_to_worker_index(self)];
}

/* the feeding side of the driver, runs in the source thread and puts an
 * incoming message to the associated queue.
 */
static void
log_threaded_dest_driver_queue(LogPipe *s, LogMessage *msg,
                               const LogPathOptions *path_options)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *)s;
  LogPathOptions local_path_options;

  LogThreadedDestWorker *dw = _lookup_worker(self, msg, log_path_options_may_reject(path_options));

  if (!dw)
    {
      log_dest_driver_reject_message(&self->super, msg, path_options);
      return;
    }

  if (!path_options->flow_control_requested)
    path_options = log_msg_break_ack(msg, path_options, &local_path_options);

  log_msg_add_ack(msg, path_options);
  log_queue_push_tail(dw->queue, log_msg_ref(msg), path_options);

  stats_counter_inc(self->metrics.processed_messages);

  log_dest_driver_queue_method(s, msg, path_options);
}

void
log_threaded_dest_worker_written_bytes_add(LogThreadedDestWorker *self, gsize b)
{
  stats_byte_counter_add(&self->metrics.written_bytes, b);
}

void
log_threaded_dest_driver_insert_msg_length_stats(LogThreadedDestDriver *self, gsize len)
{
  stats_aggregator_add_data_point(self->metrics.event_size_hist, len);
}

void
log_threaded_dest_driver_insert_batch_length_stats(LogThreadedDestDriver *self, gsize len)
{
  stats_aggregator_add_data_point(self->metrics.batch_size_bytes_hist, len);
}

void
_register_driver_aggregated_stats(LogThreadedDestDriver *self)
{
  gint level = log_pipe_is_internal(&self->super.super.super) ? STATS_LEVEL3 : STATS_LEVEL0;

  stats_aggregator_lock();

  stats_register_aggregator_hist(level, self->metrics.batch_size_events_hist_key, round_to_log2(1), 16,
                                 &self->metrics.batch_size_events_hist);
  stats_register_aggregator_hist(level, self->metrics.batch_size_bytes_hist_key, round_to_log2(512), 16,
                                 &self->metrics.batch_size_bytes_hist);
  stats_register_aggregator_hist(level, self->metrics.event_size_hist_key, round_to_log2(64), 8,
                                 &self->metrics.event_size_hist);
  stats_register_aggregator_hist(level, self->metrics.request_latency_hist_key, round_to_log2(32), 8,
                                 &self->metrics.request_latency_hist);
  stats_register_aggregator_cps(level, self->metrics.CPS_key, self->metrics.processed_key, SC_TYPE_SINGLE_VALUE,
                                &self->metrics.CPS);

  gint latency_level = log_pipe_is_internal(&self->super.super.super) ? STATS_LEVEL3 : STATS_LEVEL2;
  stats_register_aggregator_hist(latency_level, self->metrics.message_latency_key, round_to_log2(1), 20,
                                 &self->metrics.message_latency);

  stats_aggregator_unlock();
}

void
_unregister_driver_aggregated_stats(LogThreadedDestDriver *self)
{
  stats_aggregator_lock();

  stats_unregister_aggregator(&self->metrics.event_size_hist);
  stats_unregister_aggregator(&self->metrics.batch_size_events_hist);
  stats_unregister_aggregator(&self->metrics.batch_size_bytes_hist);
  stats_unregister_aggregator(&self->metrics.request_latency_hist);
  stats_unregister_aggregator(&self->metrics.message_latency);
  stats_unregister_aggregator(&self->metrics.CPS);

  stats_aggregator_unlock();
}

static void
_register_driver_stats(LogThreadedDestDriver *self, StatsClusterKeyBuilder *kb)
{
  if (!kb)
    return;

  gint level = log_pipe_is_internal(&self->super.super.super) ? STATS_LEVEL3 : STATS_LEVEL0;

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_events_total));
    self->metrics.output_events_key = stats_cluster_key_builder_build_logpipe(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_event_retries_total));
    stats_cluster_key_builder_set_legacy_alias(kb, -1, "", "");
    stats_cluster_key_builder_set_legacy_alias_name(kb, "");
    self->metrics.output_event_retries_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_legacy_alias(kb, self->stats_source | SCS_DESTINATION,
                                               self->super.super.id,
                                               _format_legacy_stats_instance(self, kb));
    stats_cluster_key_builder_set_legacy_alias_name(kb, "processed");
    self->metrics.processed_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_legacy_alias(kb, self->stats_source | SCS_DESTINATION,
                                               self->super.super.id,
                                               _format_legacy_stats_instance(self, kb));
    stats_cluster_key_builder_set_legacy_alias_name(kb, "eps");

    self->metrics.CPS_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_request_latency_seconds));
    stats_cluster_key_builder_set_unit(kb, SCU_MILLISECONDS);
    self->metrics.request_latency_hist_key = stats_cluster_key_builder_build_hist(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_event_size_bytes));
    self->metrics.event_size_hist_key = stats_cluster_key_builder_build_hist(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_batch_size_bytes));
    self->metrics.batch_size_bytes_hist_key = stats_cluster_key_builder_build_hist(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_batch_size_events));
    self->metrics.batch_size_events_hist_key = stats_cluster_key_builder_build_hist(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_active_worker_partitions));
    stats_cluster_key_builder_set_legacy_alias(kb, -1, "", "");
    stats_cluster_key_builder_set_legacy_alias_name(kb, "");
    self->metrics.active_partitions_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_workers));
    stats_cluster_key_builder_set_legacy_alias(kb, -1, "", "");
    stats_cluster_key_builder_set_legacy_alias_name(kb, "");
    self->metrics.workers_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_batch_timedout_total));
    stats_cluster_key_builder_set_legacy_alias(kb, -1, "", "");
    stats_cluster_key_builder_set_legacy_alias_name(kb, "");
    self->metrics.batch_timedout_key = stats_cluster_key_builder_build_single(kb);
  }
  stats_cluster_key_builder_pop(kb);

  stats_cluster_key_builder_push(kb);
  {
    stats_cluster_key_builder_set_name(kb, METRIC(output_event_latency_seconds));
    stats_cluster_key_builder_set_unit(kb, SCU_MILLISECONDS);
    self->metrics.message_latency_key = stats_cluster_key_builder_build_hist(kb);
  }
  stats_cluster_key_builder_pop(kb);


  gint lvl = log_pipe_is_internal(&self->super.super.super) ? STATS_LEVEL3 : STATS_LEVEL2;
  stats_lock();
  {
    stats_register_counter(level, self->metrics.output_events_key, SC_TYPE_DROPPED, &self->metrics.dropped_messages);
    stats_register_counter(level, self->metrics.output_events_key, SC_TYPE_WRITTEN, &self->metrics.written_messages);
    stats_register_counter(level, self->metrics.processed_key, SC_TYPE_SINGLE_VALUE,
                           &self->metrics.processed_messages);
    stats_register_counter(level, self->metrics.output_event_retries_key, SC_TYPE_SINGLE_VALUE,
                           &self->metrics.output_event_retries);
    stats_register_counter(level, self->metrics.workers_key, SC_TYPE_SINGLE_VALUE, &self->metrics.workers);
    stats_register_counter(level, self->metrics.batch_timedout_key, SC_TYPE_SINGLE_VALUE, &self->metrics.batch_timedout);

    if (self->worker_partition_autoscaling)
      {
        stats_register_counter(lvl, self->metrics.active_partitions_key, SC_TYPE_SINGLE_VALUE,
                               &self->metrics.active_partitions);
      }
  }
  stats_unlock();
  log_dest_driver_register_rejected_counter(&self->super, level, kb);
  _register_driver_aggregated_stats(self);
}

static void
_init_driver_sck_builder(LogThreadedDestDriver *self, StatsClusterKeyBuilder *builder)
{
  stats_cluster_key_builder_add_label(builder, stats_cluster_label("id", self->super.super.id ? : ""));
  const gchar *legacy_stats_instance = _format_legacy_stats_instance(self, builder);
  stats_cluster_key_builder_set_legacy_alias(builder, self->stats_source | SCS_DESTINATION,
                                             self->super.super.id,
                                             legacy_stats_instance);
}

static void
_unregister_driver_stats(LogThreadedDestDriver *self)
{
  _unregister_driver_aggregated_stats(self);
  stats_lock();
  {
    stats_unregister_counter(self->metrics.output_events_key, SC_TYPE_DROPPED, &self->metrics.dropped_messages);
    stats_unregister_counter(self->metrics.output_events_key, SC_TYPE_WRITTEN, &self->metrics.written_messages);
    stats_unregister_counter(self->metrics.processed_key, SC_TYPE_SINGLE_VALUE, &self->metrics.processed_messages);
    stats_unregister_counter(self->metrics.output_event_retries_key, SC_TYPE_SINGLE_VALUE,
                             &self->metrics.output_event_retries);
    stats_unregister_counter(self->metrics.active_partitions_key, SC_TYPE_SINGLE_VALUE,
                             &self->metrics.active_partitions);
    stats_unregister_counter(self->metrics.workers_key, SC_TYPE_SINGLE_VALUE, &self->metrics.workers);
    stats_unregister_counter(self->metrics.batch_timedout_key, SC_TYPE_SINGLE_VALUE, &self->metrics.batch_timedout);
  }
  stats_unlock();

  stats_cluster_key_free(self->metrics.output_events_key);
  stats_cluster_key_free(self->metrics.processed_key);
  stats_cluster_key_free(self->metrics.output_event_retries_key);
  stats_cluster_key_free(self->metrics.active_partitions_key);
  stats_cluster_key_free(self->metrics.workers_key);
  stats_cluster_key_free(self->metrics.request_latency_hist_key);
  stats_cluster_key_free(self->metrics.event_size_hist_key);
  stats_cluster_key_free(self->metrics.batch_size_events_hist_key);
  stats_cluster_key_free(self->metrics.batch_size_bytes_hist_key);
  stats_cluster_key_free(self->metrics.batch_timedout_key);
  stats_cluster_key_free(self->metrics.CPS_key);
  stats_cluster_key_free(self->metrics.message_latency_key);

}

static gchar *
_format_seqnum_persist_name(LogThreadedDestDriver *self)
{
  static gchar persist_name[256];

  g_snprintf(persist_name, sizeof(persist_name), "%s.seqnum",
             self->super.super.super.generate_persist_name((const LogPipe *)self));

  return persist_name;
}

static void
_clear_endpoint(LogThreadedDestDriver *self)
{
  g_free(self->endpoint.transport);
  g_free(self->endpoint.address);
  g_free(self->endpoint.url);
  memset(&self->endpoint, 0, sizeof(self->endpoint));
}

void
log_threaded_dest_driver_set_endpoint(LogThreadedDestDriver *self, const gchar *transport, const gchar *host,
                                      gint port)
{
  _clear_endpoint(self);
  if (!host || !host[0] || port <= 0)
    return;

  self->endpoint.transport = g_strdup(transport);
  if (strchr(host, ':'))
    self->endpoint.address = g_strdup_printf("[%s]:%d", host, port);
  else
    self->endpoint.address = g_strdup_printf("%s:%d", host, port);
}

void
log_threaded_dest_driver_set_endpoint_url(LogThreadedDestDriver *self, const gchar *url)
{
  _clear_endpoint(self);
  self->endpoint.url = g_strdup(url);
}

static void
_acquire_worker_endpoint(LogThreadedDestDriver *self, LogThreadedDestWorker *dw)
{
  if (_has_endpoint(dw))
    return;

  LogDestEndpoint *endpoint = NULL;
  if (self->endpoint.url)
    endpoint = log_dest_driver_acquire_endpoint_url(&self->super, self->endpoint.url);
  else if (self->endpoint.address)
    endpoint = log_dest_driver_acquire_endpoint(&self->super, self->endpoint.transport, self->endpoint.address);

  if (endpoint)
    log_threaded_dest_worker_set_endpoint(dw, endpoint);
}

static gboolean
_create_workers(LogThreadedDestDriver *self, gint stats_level, StatsClusterKeyBuilder *driver_sck_builder)
{
  /* compat mode has a single, embedded worker instance: _construct_worker()
   * would hand out the same instance for every index */
  g_assert(!_is_worker_compat_mode(self) || self->num_workers == 1);

  /* free previous workers array if set to cope with num_workers change */
  g_free(self->workers);
  self->workers = g_new0(LogThreadedDestWorker *, self->num_workers);

  for (self->created_workers = 0; self->created_workers < self->num_workers; self->created_workers++)
    {
      LogThreadedDestWorker *dw = _construct_worker(self, self->created_workers);

      self->workers[self->created_workers] = dw;
      _acquire_worker_endpoint(self, dw);
      if (!_acquire_worker_queue(dw, stats_level, driver_sck_builder))
        {
          /* failed worker needs to be destroyed */
          self->created_workers++;
          return FALSE;
        }
    }

  return TRUE;
}

gboolean
log_threaded_dest_driver_pre_config_init_method(LogPipe *s)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *)s;

  main_loop_worker_allocate_thread_space(self->num_workers);
  return log_pipe_pre_config_init_method(s);
}

gboolean
log_threaded_dest_driver_init_method(LogPipe *s)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *)s;
  GlobalConfig *cfg = log_pipe_get_config(s);

  if (!log_dest_driver_init_method(&self->super.super.super))
    return FALSE;

  self->under_termination = FALSE;

  if (self->time_reopen == -1)
    self->time_reopen = cfg->time_reopen;

  gpointer persisted_value = cfg_persist_config_fetch(cfg, _format_seqnum_persist_name(self));
  self->shared_seq_num = GPOINTER_TO_INT(persisted_value);

  if (!self->shared_seq_num)
    init_sequence_number(&self->shared_seq_num);

  if (self->worker_partition_key && log_template_is_literal_string(self->worker_partition_key))
    {
      msg_error("worker-partition-key() should not be literal string, use macros to form proper partitions",
                log_expr_node_location_tag(self->super.super.super.expr_node));
      return FALSE;
    }

  if (self->worker_partition_autoscaling && self->worker_partition_buckets)
    {
      msg_error("worker-partition-autoscaling() and worker-partition-buckets() cannot be used together",
                log_expr_node_location_tag(self->super.super.super.expr_node));
      return FALSE;
    }

  if (self->worker_partition_autoscaling)
    {
      g_mutex_init(&self->partition_stats_lock);
      _partition_stats_create(&self->partition_stats);
    }

  StatsClusterKeyBuilder *driver_sck_builder = stats_cluster_key_builder_new();
  _init_driver_sck_builder(self, driver_sck_builder);

  gint stats_level = log_pipe_is_internal(&self->super.super.super) ? STATS_LEVEL3 : STATS_LEVEL0;
  if (!_create_workers(self, stats_level, driver_sck_builder))
    {
      stats_cluster_key_builder_free(driver_sck_builder);
      return FALSE;
    }

  _register_driver_stats(self, driver_sck_builder);
  stats_counter_set(self->metrics.workers, self->num_workers);

  stats_cluster_key_builder_free(driver_sck_builder);
  return TRUE;
}

/* This method is only used when a LogThreadedDestDriver is directly used
 * without overriding its post_config_init method.  If there's an overridden
 * method, the caller is responsible for explicitly calling _start_workers() at
 * the end of post_config_init(). */
gboolean
log_threaded_dest_driver_start_workers(LogThreadedDestDriver *self)
{
  for (gint worker_index = 0; worker_index < self->num_workers; worker_index++)
    {
      if (!log_threaded_dest_worker_start(self->workers[worker_index]))
        return FALSE;
    }
  return TRUE;
}

gboolean
log_threaded_dest_driver_post_config_init_method(LogPipe *s)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *) s;

  if (!log_threaded_dest_driver_start_workers(self))
    return FALSE;

  return log_pipe_post_config_init_method(s);
}

static void
_destroy_worker(LogThreadedDestDriver *self, LogThreadedDestWorker *worker)
{
  if (_is_worker_compat_mode(self))
    log_threaded_dest_worker_free_method(&self->worker.instance);
  else
    log_threaded_dest_worker_free(worker);
}

static void
_destroy_workers(LogThreadedDestDriver *self)
{
  for (int i = 0; i < self->created_workers; i++)
    _destroy_worker(self, self->workers[i]);
}

gboolean
log_threaded_dest_driver_deinit_method(LogPipe *s)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *)s;

  /* NOTE: workers are shut down by the time we get here, through the
   * request_exit mechanism of main loop worker threads */

  cfg_persist_config_add(log_pipe_get_config(s),
                         _format_seqnum_persist_name(self),
                         GINT_TO_POINTER(self->shared_seq_num), NULL);

  _unregister_driver_stats(self);

  _destroy_workers(self);

  /* partition stats are reset during reload */
  if (self->worker_partition_autoscaling)
    {
      _partition_stats_destroy(&self->partition_stats);
      g_mutex_clear(&self->partition_stats_lock);
    }

  return log_dest_driver_deinit_method(s);
}


void
log_threaded_dest_driver_free(LogPipe *s)
{
  LogThreadedDestDriver *self = (LogThreadedDestDriver *)s;

  g_free(self->workers);
  log_template_unref(self->worker_partition_key);
  _clear_endpoint(self);
  g_mutex_clear(&self->wake_up_lock);
  log_dest_driver_free((LogPipe *)self);
}

void
log_threaded_dest_driver_init_instance(LogThreadedDestDriver *self, GlobalConfig *cfg)
{
  g_mutex_init(&self->wake_up_lock);
  log_dest_driver_init_instance(&self->super, cfg);

  self->super.super.super.init = log_threaded_dest_driver_init_method;
  self->super.super.super.deinit = log_threaded_dest_driver_deinit_method;
  self->super.super.super.queue = log_threaded_dest_driver_queue;
  self->super.super.super.free_fn = log_threaded_dest_driver_free;
  self->super.super.super.pre_config_init = log_threaded_dest_driver_pre_config_init_method;
  self->super.super.super.post_config_init = log_threaded_dest_driver_post_config_init_method;
  self->time_reopen = -1;
  self->batch_lines = -1;
  self->batch_timeout = -1;
  self->num_workers = 1;
  self->last_worker = 0;
  self->flags = LTDF_SEQNUM;

  self->retries_on_error_max = MAX_RETRIES_ON_ERROR_DEFAULT;
  self->retries_max = MAX_RETRIES_BEFORE_SUSPEND_DEFAULT;

  self->flush_on_key_change = FALSE;
  self->worker_partition_autoscaling_wfo = 1;
}
