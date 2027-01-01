/*
 * Copyright (c) 2002-2016 Balabit
 * Copyright (c) 2016 Viktor Juhasz <viktor.juhasz@balabit.com>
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

#include "logqueue-disk.h"
#include "logpipe.h"
#include "messages.h"
#include "serialize.h"
#include "logmsg/logmsg-serialize.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"
#include "reloc.h"
#include "qdisk.h"
#include "scratch-buffers.h"
#include "hostname.h"

#include <sys/types.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>

#define B_TO_KiB(x) ((x) / 1024)

static QueueType log_queue_disk_type = "DISK";

gboolean
log_queue_disk_stop(LogQueue *s, gboolean *persistent)
{
  LogQueueDisk *self = (LogQueueDisk *) s;
  g_assert(self->stop);

  if (!qdisk_started(self->qdisk))
    {
      *persistent = FALSE;
      return TRUE;
    }

  log_queue_queued_messages_sub(s, log_queue_get_length(s));
  return self->stop(self, persistent);
}

gboolean
log_queue_disk_load_hdr(LogQueue *s)
{
  LogQueueDisk *self = (LogQueueDisk *) s;

  /* qdisk portion is not yet started when this happens */
  g_assert(!qdisk_started(self->qdisk));
  return qdisk_load_hdr(self->qdisk);
}

gboolean
log_queue_disk_unload_hdr(LogQueue *s)
{
  LogQueueDisk *self = (LogQueueDisk *) s;
  return qdisk_unload_hdr(self->qdisk);
}

gboolean
log_queue_disk_start(LogQueue *s)
{
  LogQueueDisk *self = (LogQueueDisk *) s;

  /* qdisk portion is not yet started when this happens */
  g_assert(!qdisk_started(self->qdisk));
  g_assert(self->start);

  if (self->start(self))
    {
      log_queue_queued_messages_add(s, log_queue_get_length(s));
      /* messages missing from the file after a power loss, found while loading it */
      log_queue_dropped_messages_add(s, qdisk_get_lost_messages(self->qdisk));
      log_queue_disk_update_disk_related_counters(self);
      return TRUE;
    }

  return FALSE;
}

const gchar *
log_queue_disk_get_filename(LogQueue *s)
{
  LogQueueDisk *self = (LogQueueDisk *) s;
  return qdisk_get_filename(self->qdisk);
}

static void
_unregister_counters(LogQueueDisk *self)
{
  stats_lock();
  {
    stats_unregister_counter(&self->metrics.capacity);
    stats_unregister_counter(&self->metrics.disk_usage);
    stats_unregister_counter(&self->metrics.disk_allocated);
    stats_unregister_counter(&self->metrics.damaged_events);
  }
  stats_unlock();
}

void
log_queue_disk_free_method(LogQueueDisk *self)
{
  g_assert(!qdisk_started(self->qdisk));
  qdisk_free(self->qdisk);

  _unregister_counters(self);

  log_queue_free_method(&self->super);
}

void
log_queue_disk_update_disk_related_counters(LogQueueDisk *self)
{
  stats_counter_set(self->metrics.capacity, B_TO_KiB(qdisk_get_max_useful_space(self->qdisk)));
  stats_counter_set(self->metrics.disk_usage, B_TO_KiB(qdisk_get_used_useful_space(self->qdisk)));
  stats_counter_set(self->metrics.disk_allocated, B_TO_KiB(qdisk_get_file_size(self->qdisk)));
}

/*
 * The destination acks and rewinds messages by their number, so it has to get something for each record in the file.
 * This also makes it visible at the receiving end that a message is missing.
 */
static LogMessage *
_create_placeholder_for_damaged_message(LogQueueDisk *self, gint64 position, gsize length)
{
  gchar *text = g_strdup_printf("A message was damaged in the disk-buffer file, it cannot be delivered; "
                                "filename='%s', offset='%" G_GINT64_FORMAT "', length='%" G_GSIZE_FORMAT "'",
                                qdisk_get_filename(self->qdisk), position, length);

  LogMessage *msg = log_msg_new_internal(LOG_SYSLOG | LOG_ERR, text);
  log_msg_set_value(msg, LM_V_HOST, get_local_hostname_short(), -1);

  g_free(text);
  return msg;
}

static gboolean
_pop_disk(LogQueueDisk *self, LogMessage **msg)
{
  if (!qdisk_started(self->qdisk))
    return FALSE;

  ScratchBuffersMarker marker;
  GString *read_serialized = scratch_buffers_alloc_and_mark(&marker);

  gint64 read_head = qdisk_get_next_head_position(self->qdisk);

  if (!qdisk_pop_head(self->qdisk, read_serialized))
    {
      msg_error("Cannot read correct message from disk-queue file",
                evt_tag_str("filename", qdisk_get_filename(self->qdisk)),
                evt_tag_int("read_head", read_head));
      scratch_buffers_reclaim_marked(marker);
      return FALSE;
    }

  if (!log_queue_disk_deserialize_msg(self, read_serialized, msg))
    {
      msg_error("Cannot read correct message from disk-queue file",
                evt_tag_str("filename", qdisk_get_filename(self->qdisk)),
                evt_tag_int("read_head", read_head));
      *msg = _create_placeholder_for_damaged_message(self, read_head, read_serialized->len);
      stats_counter_inc(self->metrics.damaged_events);
    }

  scratch_buffers_reclaim_marked(marker);

  return TRUE;
}

static gboolean
_peek_disk(LogQueueDisk *self, LogMessage **msg)
{
  if (!qdisk_started(self->qdisk))
    return FALSE;

  ScratchBuffersMarker marker;
  GString *read_serialized = scratch_buffers_alloc_and_mark(&marker);

  gint64 read_head = qdisk_get_next_head_position(self->qdisk);

  if (!qdisk_peek_head(self->qdisk, read_serialized))
    {
      msg_error("Cannot read correct message from disk-queue file",
                evt_tag_str("filename", qdisk_get_filename(self->qdisk)),
                evt_tag_int("read_head", read_head));
      scratch_buffers_reclaim_marked(marker);
      return FALSE;
    }

  if (!log_queue_disk_deserialize_msg(self, read_serialized, msg))
    {
      msg_error("Cannot read correct message from disk-queue file",
                evt_tag_str("filename", qdisk_get_filename(self->qdisk)),
                evt_tag_int("read_head", read_head));
      *msg = _create_placeholder_for_damaged_message(self, read_head, read_serialized->len);
    }

  scratch_buffers_reclaim_marked(marker);

  return TRUE;
}

LogMessage *
log_queue_disk_read_message(LogQueueDisk *self, LogPathOptions *path_options)
{
  LogMessage *msg = NULL;

  if (qdisk_get_length(self->qdisk) == 0)
    return NULL;

  if (!_pop_disk(self, &msg))
    {
      msg_error("Error reading from disk-queue file, dropping disk queue",
                evt_tag_str("filename", qdisk_get_filename(self->qdisk)));

      if (!qdisk_is_read_only(self->qdisk))
        log_queue_disk_restart_corrupted(self);

      return NULL;
    }

  path_options->ack_needed = FALSE;
  return msg;
}

LogMessage *
log_queue_disk_peek_message(LogQueueDisk *self)
{
  LogMessage *msg = NULL;

  if (qdisk_get_length(self->qdisk) == 0)
    return NULL;

  if (!_peek_disk(self, &msg))
    {
      msg_error("Error reading from disk-queue file, dropping disk queue",
                evt_tag_str("filename", qdisk_get_filename(self->qdisk)));

      if (!qdisk_is_read_only(self->qdisk))
        log_queue_disk_restart_corrupted(self);

      return NULL;
    }

  return msg;
}

void
log_queue_disk_drop_message(LogQueueDisk *self, LogMessage *msg, const LogPathOptions *path_options)
{
  log_queue_dropped_messages_inc(&self->super);
  log_msg_drop(msg, path_options, AT_PROCESSED);
}

void
log_queue_disk_drop_msg_and_suspend_src(LogQueueDisk *self, LogMessage *msg, const LogPathOptions *path_options)
{
  g_assert(path_options->flow_control_requested);

  log_queue_dropped_messages_inc(&self->super);
  log_msg_drop(msg, path_options, AT_SUSPENDED);
}

static gchar *
_get_next_corrupted_filename(const gchar *filename)
{
  GString *corrupted_filename = g_string_new(NULL);

  for (gint i = 1; i < 10000; i++)
    {
      if (i == 1)
        g_string_printf(corrupted_filename, "%s.corrupted", filename);
      else
        g_string_printf(corrupted_filename, "%s.corrupted-%d", filename, i);

      struct stat st;
      if (stat(corrupted_filename->str, &st) < 0)
        return g_string_free(corrupted_filename, FALSE);
    }

  msg_error("Failed to calculate filename for corrupted disk-queue",
            evt_tag_str(EVT_TAG_FILENAME, filename));

  return NULL;
}

static void
_restart_diskq(LogQueueDisk *self)
{
  g_assert(self->start);
  g_assert(self->stop);

  const gchar *filename = qdisk_get_filename(self->qdisk);

  if (self->stop_corrupted)
    {
      if (!self->stop_corrupted(self))
        {
          msg_error("Failed to stop corrupted disk-queue-file",
                    evt_tag_str(EVT_TAG_FILENAME, filename));
        }
    }
  else
    {
      gboolean persistent;
      if (!self->stop(self, &persistent))
        {
          msg_error("Failed to stop corrupted disk-queue-file",
                    evt_tag_str(EVT_TAG_FILENAME, filename));
        }
    }

  gchar *new_file = _get_next_corrupted_filename(filename);
  if (!new_file || rename(filename, new_file) < 0)
    {
      msg_error("Moving corrupt disk-queue failed",
                evt_tag_str(EVT_TAG_FILENAME, filename),
                evt_tag_error(EVT_TAG_OSERROR));
    }
  g_free(new_file);

  if (!self->start(self))
    {
      g_assert(FALSE && "Failed to restart a corrupted disk-queue file, baling out.");
    }
}

void
log_queue_disk_restart_corrupted(LogQueueDisk *self)
{
  gsize queued_messages = stats_counter_get(self->super.metrics.owned.queued_messages);

  _restart_diskq(self);
  log_queue_queued_messages_reset(&self->super);

  /* a non-reliable queue keeps the messages that are in the memory */
  gsize kept_messages = stats_counter_get(self->super.metrics.owned.queued_messages);
  if (queued_messages > kept_messages)
    log_queue_dropped_messages_add(&self->super, queued_messages - kept_messages);

  log_queue_disk_update_disk_related_counters(self);
}

static void
_register_counter(gint stats_level, StatsClusterKeyBuilder *builder, const gchar *name, StatsCounterItem **counter)
{
  stats_cluster_key_builder_set_name(builder, name);

  StatsClusterKey *sc_key = stats_cluster_key_builder_build_single(builder);
  stats_register_counter(stats_level, sc_key, SC_TYPE_SINGLE_VALUE, counter);
  stats_cluster_key_free(sc_key);
}

static void
_register_counters(LogQueueDisk *self, gint stats_level, StatsClusterKeyBuilder *builder)
{
  if (!builder)
    return;

  stats_lock();
  stats_cluster_key_builder_push(builder);
  {
    /* Up to 4 TiB with 32 bit atomic counters. */
    stats_cluster_key_builder_set_unit(builder, SCU_KIB);
    _register_counter(stats_level, builder, "capacity_bytes", &self->metrics.capacity);
    _register_counter(stats_level, builder, "disk_usage_bytes", &self->metrics.disk_usage);
    _register_counter(stats_level, builder, "disk_allocated_bytes", &self->metrics.disk_allocated);

    stats_cluster_key_builder_set_unit(builder, SCU_NONE);
    _register_counter(stats_level, builder, "damaged_events_total", &self->metrics.damaged_events);
  }
  stats_cluster_key_builder_pop(builder);
  stats_unlock();
}

void
log_queue_disk_init_instance(LogQueueDisk *self, DiskQueueOptions *options, const gchar *qdisk_file_id,
                             const gchar *filename, const gchar *persist_name, gint stats_level,
                             StatsClusterKeyBuilder *driver_sck_builder,
                             StatsClusterKeyBuilder *queue_sck_builder)
{
  if (queue_sck_builder)
    {
      stats_cluster_key_builder_push(queue_sck_builder);
      stats_cluster_key_builder_set_name_prefix(queue_sck_builder, "disk_queue_");
      stats_cluster_key_builder_add_label(queue_sck_builder, stats_cluster_label("path", filename));
      stats_cluster_key_builder_add_label(queue_sck_builder,
                                          stats_cluster_label("reliable", options->reliable ? "true" : "false"));
    }

  log_queue_init_instance(&self->super, persist_name, stats_level, driver_sck_builder, queue_sck_builder);
  self->super.type = log_queue_disk_type;

  self->compaction = options->compaction;

  self->qdisk = qdisk_new(options, qdisk_file_id, filename);
  _register_counters(self, stats_level, queue_sck_builder);

  if (queue_sck_builder)
    stats_cluster_key_builder_pop(queue_sck_builder);
}

static gboolean
_serialize_msg(SerializeArchive *sa, gpointer user_data)
{
  LogQueueDisk *self = ((gpointer *) user_data)[0];
  LogMessage *msg = ((gpointer *) user_data)[1];

  return log_msg_serialize(msg, sa, self->compaction ? LMSF_COMPACTION : 0);
}

gboolean
log_queue_disk_serialize_msg(LogQueueDisk *self, LogMessage *msg, GString *serialized)
{
  gpointer user_data[] = { self, msg };
  GError *error = NULL;

  if (!qdisk_serialize(serialized, _serialize_msg, user_data, &error))
    {
      msg_error("Error serializing message for the disk-queue file",
                evt_tag_str("error", error->message),
                evt_tag_str("persist-name", self->super.persist_name));
      g_error_free(error);
      return FALSE;
    }

  return TRUE;
}

static gboolean
_deserialize_msg(SerializeArchive *sa, gpointer user_data)
{
  LogMessage **pmsg = user_data;

  *pmsg = log_msg_deserialize(sa);
  return *pmsg != NULL;
}

gboolean
log_queue_disk_deserialize_msg(LogQueueDisk *self, GString *serialized, LogMessage **msg)
{
  LogMessage *local_msg = NULL;
  GError *error = NULL;

  if (!qdisk_deserialize(serialized, _deserialize_msg, &local_msg, &error))
    {
      msg_error("Error deserializing message from the disk-queue file",
                evt_tag_str("error", error->message),
                evt_tag_str("persist-name", self->super.persist_name));
      log_msg_unref(local_msg);
      g_error_free(error);
      return FALSE;
    }

  *msg = local_msg;

  return TRUE;
}

QueueType
log_queue_disk_get_type(void)
{
  return log_queue_disk_type;
}

void
log_queue_disk_set_options(LogQueueDisk *self, DiskQueueOptions *options)
{
  qdisk_set_options(self->qdisk, options);
}

void
log_queue_disk_update_capacity_bytes_if_needed(LogQueueDisk *self)
{
  qdisk_update_capacity_bytes_if_needed(self->qdisk);
  log_queue_disk_update_disk_related_counters(self);
}

gboolean
log_queue_disk_has_compatible_options(LogQueueDisk *self, DiskQueueOptions *options)
{
  return qdisk_is_compatible(self->qdisk, options);
}
