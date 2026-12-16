/*
 * Copyright (c) 2025 Hofi <hofione@gmail.com>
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

/*
 * Original implementation sourced from https://github.com/syslog-ng/syslog-ng/pull/5564.
 * The license has been upgraded from GPL-2.0-or-later to GPL-3.0-or-later.
 */

#ifndef KAFKA_SOURCE_PERSIST_H
#define KAFKA_SOURCE_PERSIST_H

#include "syslog-ng.h"
#include "persist-state.h"
#include "kafka-source-driver.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wignored-qualifiers"
#include <librdkafka/rdkafka.h>
#pragma GCC diagnostic pop

typedef struct _KafkaSourcePersist KafkaSourcePersist;

/* "<topic>#<partition>": the key the driver looks the KafkaSourcePersist
 * instances up by, and the persist entry name used up to 4.31 */
gchar *kafka_source_persist_format_name(const gchar *topic, int32_t partition, gchar *name, gsize name_size);
/* "<driver persist name>.<topic>#<partition>": the persist entry name of a
 * partition's bookmark, one per kafka() source; the caller frees it */
gchar *kafka_source_persist_format_entry_name(KafkaSourceDriver *owner, const gchar *topic, int32_t partition);

KafkaSourcePersist *kafka_source_persist_new(KafkaSourceDriver *owner);
void kafka_source_persist_ref(KafkaSourcePersist *self);
void kafka_source_persist_unref(KafkaSourcePersist *self);
gboolean kafka_source_persist_init(KafkaSourcePersist *self,
                                   PersistState *state,
                                   const gchar *topic,
                                   int32_t partition,
                                   int64_t override_position,
                                   gboolean use_offset_tracker);
void kafka_source_persist_invalidate(KafkaSourcePersist *self);
void kafka_source_persist_track_offset(KafkaSourcePersist *self, int64_t offset);
gboolean kafka_source_persist_matching(KafkaSourcePersist *self,
                                       const gchar *topic,
                                       int32_t partition);
/* Lock must be held before calling */
gboolean kafka_source_persist_remote_is_valid(KafkaSourcePersist *self);
int32_t kafka_source_persist_get_partition(KafkaSourcePersist *self);
const gchar *kafka_source_persist_get_topic(KafkaSourcePersist *self);

void kafka_source_persist_fill_bookmark(KafkaSourcePersist *self,
                                        Bookmark *bookmark,
                                        int64_t offset);
void kafka_source_persist_load_position(KafkaSourcePersist *self,
                                        int64_t *offset);

#endif
