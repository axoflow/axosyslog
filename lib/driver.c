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

#include "driver.h"
#include "logqueue-fifo.h"
#include "afinter.h"
#include "cfg-tree.h"
#include "messages.h"
#include "metrics/metric-names.h"
#include "stats/stats-cluster-logpipe.h"
#include "endpoint/endpoint-registry.h"

#include <string.h>

/* LogDriverPlugin */

void
log_driver_plugin_free_method(LogDriverPlugin *self)
{
  g_free(self);
}

void
log_driver_plugin_init_instance(LogDriverPlugin *self, const gchar *name)
{
  self->name = name;
  self->free_fn = log_driver_plugin_free_method;
}

/* LogDriver */

gboolean
log_driver_add_plugin(LogDriver *self, LogDriverPlugin *plugin)
{
  g_assert(plugin->name);
  if (log_driver_lookup_plugin(self, plugin->name))
    {
      msg_error("Another instance of this plugin is registered in this driver, unable to register plugin again",
                evt_tag_str("driver", self->id),
                evt_tag_str("plugin", plugin->name));
      return FALSE;

    }
  self->plugins = g_list_append(self->plugins, plugin);
  return TRUE;
}

LogDriverPlugin *
log_driver_lookup_plugin(LogDriver *self, const gchar *plugin_name)
{
  for (GList *l = self->plugins; l; l = l->next)
    {
      LogDriverPlugin *plugin = (LogDriverPlugin *) l->data;

      if (strcmp(plugin->name, plugin_name) == 0)
        return plugin;
    }
  return NULL;
}

static gboolean
log_driver_pre_init_method(LogPipe *s)
{
  LogDriver *self = (LogDriver *) s;
  gboolean success = TRUE;
  GList *l;

  for (l = self->plugins; l; l = l->next)
    {
      if (!log_driver_plugin_attach((LogDriverPlugin *) l->data, self))
        success = FALSE;
    }
  return success;
}

/* undoes log_driver_plugin_init() of the plugins before @until */
static void
_deinit_plugins(LogDriver *self, GList *until)
{
  for (GList *l = self->plugins; l != until; l = l->next)
    log_driver_plugin_deinit((LogDriverPlugin *) l->data, self);
}

static gboolean
log_driver_post_init_method(LogPipe *s)
{
  LogDriver *self = (LogDriver *) s;

  for (GList *l = self->plugins; l; l = l->next)
    {
      if (!log_driver_plugin_init((LogDriverPlugin *) l->data, self))
        {
          _deinit_plugins(self, l);
          return FALSE;
        }
    }
  return TRUE;
}

static void
log_driver_pre_deinit_method(LogPipe *s)
{
  _deinit_plugins((LogDriver *) s, NULL);
}

static void
log_driver_post_deinit_method(LogPipe *s)
{
  LogDriver *self = (LogDriver *) s;
  GList *l;

  for (l = self->plugins; l; l = l->next)
    {
      log_driver_plugin_detach((LogDriverPlugin *) l->data, self);
    }
}

gboolean
log_driver_init_method(LogPipe *s)
{
  return TRUE;
}

gboolean
log_driver_deinit_method(LogPipe *s)
{
  return TRUE;
}

/* NOTE: intentionally static, as only cDriver or LogDestDriver will derive from LogDriver */
static void
log_driver_free(LogPipe *s)
{
  LogDriver *self = (LogDriver *) s;
  GList *l;

  for (l = self->plugins; l; l = l->next)
    {
      log_driver_plugin_free((LogDriverPlugin *) l->data);
    }
  if (self->plugins)
    {
      g_list_free(self->plugins);
    }
  if (self->group)
    g_free(self->group);
  if (self->id)
    g_free(self->id);

  signal_slot_connector_free(self->signal_slot_connector);

  log_pipe_free_method(s);
}

/* NOTE: intentionally static, as only LogSrcDriver or LogDestDriver will derive from LogDriver */
static void
log_driver_init_instance(LogDriver *self, GlobalConfig *cfg)
{
  log_pipe_init_instance(&self->super, cfg);
  self->super.flags |= PIF_CONFIG_RELATED + PIF_SYNC_FILTERX_TO_MSG;
  self->super.free_fn = log_driver_free;
  self->super.pre_init = log_driver_pre_init_method;
  self->super.init = log_driver_init_method;
  self->super.post_init = log_driver_post_init_method;
  self->super.pre_deinit = log_driver_pre_deinit_method;
  self->super.deinit = log_driver_deinit_method;
  self->super.post_deinit = log_driver_post_deinit_method;

  self->signal_slot_connector = signal_slot_connector_new();
}

/* LogSrcDriver */

static gboolean
log_src_driver_pre_init_method(LogPipe *s)
{
  LogSrcDriver *self = (LogSrcDriver *) s;
  GlobalConfig *cfg = log_pipe_get_config(&self->super.super);

  if (!self->super.group)
    {
      self->super.group = cfg_tree_get_rule_name(&cfg->tree, ENC_SOURCE, s->expr_node);
      self->group_len = strlen(self->super.group);
      self->super.id = cfg_tree_get_child_id(&cfg->tree, ENC_SOURCE, s->expr_node);
    }
  return log_driver_pre_init_method(s);
}

static void
_log_src_driver_register_counters(LogSrcDriver *self)
{
  gint level = log_pipe_is_internal(&self->super.super) ? STATS_LEVEL3 : STATS_LEVEL0;

  stats_lock();
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_GROUP, self->super.group, NULL );
  stats_register_counter(level, &sc_key, SC_TYPE_PROCESSED,
                         &self->super.processed_group_messages);
  stats_cluster_logpipe_key_legacy_set(&sc_key,  SCS_CENTER, NULL, "received" );
  stats_register_counter(level, &sc_key, SC_TYPE_PROCESSED, &self->received_global_messages);
  stats_unlock();
}

gboolean
log_src_driver_init_method(LogPipe *s)
{
  LogSrcDriver *self = (LogSrcDriver *) s;

  if (!log_driver_init_method(s))
    return FALSE;

  _log_src_driver_register_counters(self);

  return TRUE;
}

static void
_log_src_driver_unregister_counters(LogSrcDriver *self)
{
  stats_lock();
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_GROUP, self->super.group, NULL );
  stats_unregister_counter(&sc_key, SC_TYPE_PROCESSED,
                           &self->super.processed_group_messages);
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_CENTER, NULL, "received" );
  stats_unregister_counter(&sc_key, SC_TYPE_PROCESSED, &self->received_global_messages);
  stats_unlock();
}

gboolean
log_src_driver_deinit_method(LogPipe *s)
{
  LogSrcDriver *self = (LogSrcDriver *) s;

  if (!log_driver_deinit_method(s))
    return FALSE;

  _log_src_driver_unregister_counters(self);

  return TRUE;
}

void
log_src_driver_queue_method(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  LogSrcDriver *self = (LogSrcDriver *) s;
  GlobalConfig *cfg = log_pipe_get_config(s);

  /* $SOURCE */

  if (msg->flags & LF_LOCAL)
    afinter_postpone_mark(cfg->mark_freq);

  log_msg_set_value(msg, LM_V_SOURCE, self->super.group, self->group_len);
  stats_counter_inc(self->super.processed_group_messages);
  stats_counter_inc(self->received_global_messages);
  log_pipe_forward_msg(s, msg, path_options);
}

void
log_src_driver_init_instance(LogSrcDriver *self, GlobalConfig *cfg)
{
  log_driver_init_instance(&self->super, cfg);
  self->super.super.pre_init = log_src_driver_pre_init_method;
  self->super.super.init = log_src_driver_init_method;
  self->super.super.deinit = log_src_driver_deinit_method;
  self->super.super.queue = log_src_driver_queue_method;
  self->super.super.flags |= PIF_SOURCE;
}

void
log_src_driver_free(LogPipe *s)
{
  log_driver_free(s);
}

/* LogDestDriver */

static LogQueue *
_create_memory_queue(LogDestDriver *self, const gchar *persist_name, gint stats_level,
                     StatsClusterKeyBuilder *driver_sck_builder, StatsClusterKeyBuilder *queue_sck_builder)
{
  GlobalConfig *cfg = log_pipe_get_config(&self->super.super);

  gint log_fifo_size = self->log_fifo_size < 0 ? cfg->log_fifo_size : self->log_fifo_size;

  return log_queue_fifo_new(log_fifo_size, persist_name, stats_level, driver_sck_builder, queue_sck_builder);
}

/* returns a reference */
static LogQueue *
log_dest_driver_acquire_memory_queue(LogDestDriver *self, const gchar *persist_name, gint stats_level,
                                     StatsClusterKeyBuilder *driver_sck_builder,
                                     StatsClusterKeyBuilder *queue_sck_builder)
{
  GlobalConfig *cfg = log_pipe_get_config(&self->super.super);
  LogQueue *queue = NULL;

  if (persist_name)
    queue = cfg_persist_config_fetch(cfg, persist_name);

  if (queue && !log_queue_has_type(queue, log_queue_fifo_get_type()))
    {
      log_queue_unref(queue);
      queue = NULL;
    }

  if (!queue)
    {
      queue = _create_memory_queue(self, persist_name, stats_level, driver_sck_builder, queue_sck_builder);
      log_queue_set_throttle(queue, self->throttle);
    }
  return queue;
}

/* consumes the reference in @q */
static void
log_dest_driver_release_queue_method(LogDestDriver *self, LogQueue *q)
{
  GlobalConfig *cfg = log_pipe_get_config(&self->super.super);

  /* we only save the LogQueue instance if it contains data */
  if (q->persist_name && log_queue_keep_on_reload(q) > 0)
    {
      cfg_persist_config_add(cfg, q->persist_name, q, (GDestroyNotify) log_queue_unref);
    }
  else
    {
      log_queue_unref(q);
    }
}

void
log_dest_driver_queue_method(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  LogDestDriver *self = (LogDestDriver *) s;

  stats_counter_inc(self->super.processed_group_messages);
  stats_counter_inc(self->queued_global_messages);
  log_path_options_mark_accepted(path_options);
  log_pipe_forward_msg(s, msg, path_options);
}

/* @driver_sck_builder is the one the queues of this destination were
 * acquired with, so the counter ends up next to their output_events_total
 * counters, sharing their legacy alias.  The counter is shared by every
 * queue of the destination, only the first call registers it. */
void
log_dest_driver_register_rejected_counter(LogDestDriver *self, gint stats_level,
                                          StatsClusterKeyBuilder *driver_sck_builder)
{
  if (self->rejected_messages_key)
    return;

  stats_cluster_key_builder_push(driver_sck_builder);
  {
    stats_cluster_key_builder_set_name(driver_sck_builder, METRIC(output_events_total));
    self->rejected_messages_key = stats_cluster_key_builder_build_logpipe(driver_sck_builder);
  }
  stats_cluster_key_builder_pop(driver_sck_builder);

  stats_lock();
  stats_register_counter(stats_level, self->rejected_messages_key, SC_TYPE_REJECTED, &self->rejected_messages);
  stats_unlock();
}

static void
_log_dest_driver_unregister_rejected_counter(LogDestDriver *self)
{
  if (!self->rejected_messages_key)
    return;

  stats_lock();
  stats_unregister_counter(self->rejected_messages_key, SC_TYPE_REJECTED, &self->rejected_messages);
  stats_unlock();

  stats_cluster_key_free(self->rejected_messages_key);
  self->rejected_messages_key = NULL;
}

/* the destination is unreachable and the message is on a
 * flags(destination-failover) path with another alternative to try: refuse
 * it instead of buffering, see log_multiplexer_queue() */
void
log_dest_driver_reject_message(LogDestDriver *self, LogMessage *msg, const LogPathOptions *path_options)
{
  log_path_options_mark_rejected(path_options);
  stats_counter_inc(self->rejected_messages);
  log_msg_drop(msg, path_options, AT_PROCESSED);
}

/* endpoints */

static LogDestEndpoint *
_track_endpoint(LogDestDriver *self, LogDestEndpoint *endpoint)
{
  if (!endpoint)
    return NULL;

  /* allocated on demand: test drivers built on a bare LogDestDriver never run log_dest_driver_free() */
  if (!self->endpoints)
    self->endpoints = g_ptr_array_new();
  g_ptr_array_add(self->endpoints, endpoint);
  return endpoint;
}

/* returns a reference, NULL if the address is not a valid endpoint address */
LogDestEndpoint *
log_dest_driver_acquire_endpoint(LogDestDriver *self, const gchar *transport, const gchar *address)
{
  return _track_endpoint(self, log_dest_endpoint_registry_acquire(transport, address));
}

/* returns a reference, NULL if @url has no scheme and authority */
LogDestEndpoint *
log_dest_driver_acquire_endpoint_url(LogDestDriver *self, const gchar *url)
{
  return _track_endpoint(self, log_dest_endpoint_registry_acquire_url(url));
}

void
log_dest_driver_release_endpoint(LogDestDriver *self, LogDestEndpoint *endpoint)
{
  if (!endpoint)
    return;

  gboolean found = self->endpoints && g_ptr_array_remove(self->endpoints, endpoint);
  g_assert(found);
  log_dest_endpoint_registry_release(endpoint);
}

static gboolean
_endpoint_seen_before(LogDestDriver *self, guint index)
{
  LogDestEndpoint *endpoint = g_ptr_array_index(self->endpoints, index);

  for (guint i = 0; i < index; i++)
    {
      if (g_ptr_array_index(self->endpoints, i) == endpoint)
        return TRUE;
    }
  return FALSE;
}

gboolean
log_dest_driver_foreach_endpoint(LogDestDriver *self, LogDestDriverEndpointFunc func, gpointer user_data)
{
  if (!self->endpoints)
    return TRUE;

  for (guint i = 0; i < self->endpoints->len; i++)
    {
      if (_endpoint_seen_before(self, i))
        continue;
      if (!func(g_ptr_array_index(self->endpoints, i), user_data))
        return FALSE;
    }
  return TRUE;
}

static void
_log_dest_driver_release_endpoints(LogDestDriver *self)
{
  if (!self->endpoints)
    return;

  while (self->endpoints->len > 0)
    log_dest_driver_release_endpoint(self, g_ptr_array_index(self->endpoints, self->endpoints->len - 1));
  g_ptr_array_free(self->endpoints, TRUE);
  self->endpoints = NULL;
}

static gboolean
log_dest_driver_pre_init_method(LogPipe *s)
{
  LogDestDriver *self = (LogDestDriver *) s;
  GlobalConfig *cfg = log_pipe_get_config(&self->super.super);

  if (!self->super.group)
    {
      self->super.group = cfg_tree_get_rule_name(&cfg->tree, ENC_DESTINATION, s->expr_node);
      self->super.id = cfg_tree_get_child_id(&cfg->tree, ENC_DESTINATION, s->expr_node);
    }
  return log_driver_pre_init_method(s);
}

static void
_log_dest_driver_register_counters(LogDestDriver *self)
{
  gint level = log_pipe_is_internal(&self->super.super) ? STATS_LEVEL3 : STATS_LEVEL0;

  stats_lock();
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_DESTINATION | SCS_GROUP, self->super.group, NULL );
  stats_register_counter(level, &sc_key, SC_TYPE_PROCESSED,
                         &self->super.processed_group_messages);
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_CENTER, NULL, "queued" );
  stats_register_counter(level, &sc_key, SC_TYPE_PROCESSED, &self->queued_global_messages);
  stats_unlock();
}

gboolean
log_dest_driver_init_method(LogPipe *s)
{
  LogDestDriver *self = (LogDestDriver *) s;

  if (!log_driver_init_method(s))
    return FALSE;

  _log_dest_driver_register_counters(self);

  return TRUE;
}

static void
_log_dest_driver_unregister_counters(LogDestDriver *self)
{
  stats_lock();
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_DESTINATION | SCS_GROUP, self->super.group, NULL );
  stats_unregister_counter(&sc_key, SC_TYPE_PROCESSED,
                           &self->super.processed_group_messages);
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_CENTER, NULL, "queued" );
  stats_unregister_counter(&sc_key, SC_TYPE_PROCESSED, &self->queued_global_messages);
  stats_unlock();
}

static inline void
_log_dest_driver_release_queues(LogDestDriver *self)
{
  GList *l, *l_next;

  for (l = self->queues; l; l = l_next)
    {
      LogQueue *q = (LogQueue *) l->data;

      /* the GList struct will be freed by log_dest_driver_release_queue */
      l_next = l->next;

      /* we have to pass a reference to log_dest_driver_release_queue(),
       * which automatically frees the ref on the list too */
      log_dest_driver_release_queue(self, log_queue_ref(q));
    }

  g_assert(self->queues == NULL);
}

gboolean
log_dest_driver_deinit_method(LogPipe *s)
{
  LogDestDriver *self = (LogDestDriver *) s;

  _log_dest_driver_release_queues(self);

  _log_dest_driver_unregister_counters(self);
  _log_dest_driver_unregister_rejected_counter(self);

  if (!log_driver_deinit_method(s))
    return FALSE;
  return TRUE;
}

void
log_dest_driver_init_instance(LogDestDriver *self, GlobalConfig *cfg)
{
  log_driver_init_instance(&self->super, cfg);
  self->super.super.pre_init = log_dest_driver_pre_init_method;
  self->super.super.init = log_dest_driver_init_method;
  self->super.super.deinit = log_dest_driver_deinit_method;
  self->super.super.queue = log_dest_driver_queue_method;
  self->acquire_queue = log_dest_driver_acquire_memory_queue;
  self->release_queue = log_dest_driver_release_queue_method;
  self->log_fifo_size = -1;
  self->throttle = 0;
}

void
log_dest_driver_free(LogPipe *s)
{
  LogDestDriver *self = (LogDestDriver *) s;

  /* half-initialized pipes can't release their queue in deinit() */
  _log_dest_driver_release_queues(self);
  _log_dest_driver_unregister_rejected_counter(self);
  /* drivers release their endpoints in deinit(), unless they failed half-way */
  _log_dest_driver_release_endpoints(self);

  log_driver_free(s);
}
