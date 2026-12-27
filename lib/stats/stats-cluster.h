/*
 * Copyright (c) 2002-2017 Balabit
 * Copyright (c) 1998-2013 Balázs Scheidler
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
#ifndef STATS_CLUSTER_H_INCLUDED
#define STATS_CLUSTER_H_INCLUDED 1

#include "stats/stats-counter.h"
#include "stats/stats-cluster-logpipe.h"
#include "metrics/metric-names.h"

enum
{
  /* direction bits, used to distinguish between source/destination drivers */
  SCS_SOURCE         = 0x0100,
  SCS_DESTINATION    = 0x0200,
  SCS_GROUP          = 1,
  SCS_GLOBAL,
  SCS_CENTER,
  SCS_HOST,
  SCS_SENDER,
  SCS_PROGRAM,
  SCS_SEVERITY,
  SCS_FACILITY,
  SCS_TAG,
  SCS_FILTER,
  SCS_PARSER,
  SCS_SOURCE_MASK    = 0xff
};

typedef enum _StatsClusterUnit
{
  SCU_NONE = 0,

  SCU_SECONDS,
  SCU_MINUTES,
  SCU_HOURS,
  SCU_MILLISECONDS,
  SCU_NANOSECONDS,

  SCU_BYTES,
  SCU_KIB,
  SCU_MIB,
  SCU_GIB,
} StatsClusterUnit;

typedef struct _StatsCounterGroup StatsCounterGroup;
typedef struct _StatsCounterGroupInit StatsCounterGroupInit;
typedef struct _StatsCluster StatsCluster;

struct _StatsCounterGroup
{
  StatsCounterItem *counters;
  gchar **counter_names;
  guint16 capacity;
  gboolean (*get_type_label)(StatsCounterGroup *self, StatsCluster *cluster, gint type, StatsClusterLabel *label);
  void (*get_type_formatting)(StatsCounterGroup *self, StatsCluster *cluster, gint type,
                              StatsClusterUnit *stored_unit);
  const gchar *(*get_type_name_suffix)(StatsCounterGroup *self, StatsCluster *cluster, gint type);
  gsize (*get_type_value)(StatsCounterGroup *self, StatsCluster *cluster, gint type);
  void (*free_fn)(StatsCounterGroup *self);
};

struct _StatsCounterGroupInit
{
  union
  {
    gchar **names;
    const gchar *name;
  } counter;
  /* the number of counters, allocated together with the cluster */
  guint16 capacity;
  void (*init)(StatsCounterGroupInit *self, StatsCounterGroup *counter_group);
  gboolean (*equals)(const StatsCounterGroupInit *self, const StatsCounterGroupInit *other);
  void (*clone)(StatsCounterGroupInit *dst, const StatsCounterGroupInit *src);
  void (*cloned_free)(StatsCounterGroupInit *self);
};

gboolean stats_counter_group_init_equals(const StatsCounterGroupInit *self, const StatsCounterGroupInit *other);

void stats_counter_group_free(StatsCounterGroup *self);

struct _StatsClusterLabel
{
  const gchar *name;
  const gchar *value;
  guint32 name_len;
  guint32 value_len;
};

static inline StatsClusterLabel
stats_cluster_label(const gchar *name, const gchar *value)
{
  return (StatsClusterLabel)
  {
    .name = name, .value = value,
                  .name_len = (guint32) (name ? strlen(name) : 0),
                  .value_len = (guint32) (value ? strlen(value) : 0),
  };
}

static inline StatsClusterLabel
stats_cluster_label_len(const gchar *name, gsize name_len, const gchar *value, gsize value_len)
{
  return (StatsClusterLabel)
  {
    .name = name, .value = value,
                  .name_len = (guint32) name_len,
                  .value_len = (guint32) value_len,
  };
}

/* orders like strcmp(), but by name_len: names need not be NUL terminated,
 * see stats_cluster_labels_sort() */
static inline gint
stats_cluster_label_name_cmp(const StatsClusterLabel *lhs, const StatsClusterLabel *rhs)
{
  gint result = memcmp(lhs->name, rhs->name, MIN(lhs->name_len, rhs->name_len));
  if (result)
    return result;
  return (lhs->name_len > rhs->name_len) - (lhs->name_len < rhs->name_len);
}

static inline gboolean
stats_cluster_label_name_equals(const StatsClusterLabel *label, const gchar *name, gsize name_len)
{
  return label->name_len == name_len && memcmp(label->name, name, name_len) == 0;
}

/* the labels of a key packed into a single block, see
 * stats_cluster_labels_pack() */
typedef struct _StatsClusterLabelsBlob
{
  const gchar *data;
  gsize len;
  guint hash;
} StatsClusterLabelsBlob;

struct _StatsClusterKey
{
  const gchar *name;
  StatsClusterLabel *labels;
  gsize labels_len;

  /* Optional: the labels packed into a single block (see
   * stats_cluster_labels_pack()) and its hash.  Equal labels give
   * equal blocks, so a key that has one is hashed and compared as one
   * memory block instead of label by label.  Borrowed in a key being looked
   * up, owned by a cloned key, which always has one. */
  StatsClusterLabelsBlob labels_blob;

  struct
  {
    StatsClusterUnit stored_unit;
  } formatting;

  struct
  {
    const gchar *id;
    /* syslog-ng component/driver/subsystem that registered this cluster */
    guint16 component;
    const gchar *instance;
    guint set:1;
  } legacy;
  StatsCounterGroupInit counter_group_init;
};

void stats_cluster_key_add_unit(StatsClusterKey *key, StatsClusterUnit stored_unit);

void stats_cluster_labels_sort(StatsClusterLabel *labels, gsize labels_len);
gsize stats_cluster_labels_packed_size(const StatsClusterLabel *labels, gsize labels_len);
void stats_cluster_labels_pack_to(const StatsClusterLabel *labels, gsize labels_len, gchar *dst);
void stats_cluster_labels_pack(const StatsClusterLabel *labels, gsize labels_len, GString *blob);
guint stats_cluster_labels_blob_hash(const gchar *data, gsize len);
void stats_cluster_labels_blob_init(StatsClusterLabelsBlob *self, const gchar *data, gsize len);
void stats_cluster_key_set_labels_blob(StatsClusterKey *self, const StatsClusterLabelsBlob *blob);


/* NOTE: This struct can only be used by the stats implementation and not by client code. */

/* StatsCluster encapsulates a set of related counters that are registered
 * to the same stats source.  In a lot of cases, the same stats source uses
 * multiple counters, so keeping them at the same location makes sense.
 *
 * This also improves performance for dynamic counters that relate to
 * information found in the log stream.  In that case multiple counters can
 * be registered with a single hash lookup */
struct _StatsCluster
{
  StatsClusterKey key;
  StatsCounterGroup counter_group;
  guint32 live_mask;
  guint32 use_count;
  gchar *query_key;
  guint8 dynamic:1;
  /* counter_group.counters points here: each counter is stored at the index
   * of its type, so the cluster can be found from the counter's address */
  StatsCounterItem counters[];
};

/* Only valid while the counter is registered, as the cluster may be freed
 * once all of its counters are unregistered. */
static inline StatsCluster *
stats_counter_get_cluster(StatsCounterItem *counter)
{
  StatsCluster *self = (StatsCluster *) ((gchar *) (counter - counter->type) - G_STRUCT_OFFSET(StatsCluster, counters));

#if SYSLOG_NG_ENABLE_DEBUG
  g_assert(counter->type >= 0 && counter->type < self->counter_group.capacity);
#endif
  return self;
}

typedef void (*StatsForeachCounterFunc)(StatsCluster *sc, gint type, StatsCounterItem *counter, gpointer user_data);

void stats_cluster_init(void);
void stats_cluster_deinit(void);

guint stats_register_type(const gchar *type_name);
const gchar *stats_cluster_get_type_name(StatsCluster *self, gint type);
const gchar *stats_cluster_get_component_name(StatsCluster *self, gchar *buf, gsize buf_len);

void stats_cluster_foreach_counter(StatsCluster *self, StatsForeachCounterFunc func, gpointer user_data);

StatsClusterKey *stats_cluster_key_clone(StatsClusterKey *dst, const StatsClusterKey *src);
void stats_cluster_key_cloned_free(StatsClusterKey *self);
void stats_cluster_key_free(StatsClusterKey *self);
gboolean stats_cluster_key_equal(const StatsClusterKey *key1, const StatsClusterKey *key2);
guint stats_cluster_key_hash(const StatsClusterKey *self);

StatsCounterItem *stats_cluster_track_counter(StatsCluster *self, gint type);
StatsCounterItem *stats_cluster_get_counter(StatsCluster *self, gint type);
void stats_cluster_untrack_counter(StatsCluster *self, gint type, StatsCounterItem **counter);
gboolean stats_cluster_is_alive(StatsCluster *self, gint type);
void stats_cluster_reset_counter_if_needed(StatsCluster *sc, StatsCounterItem *counter);

static inline gboolean
stats_cluster_is_orphaned(StatsCluster *self)
{
  return self->use_count == 0;
}

static inline gboolean
stats_cluster_get_type_label(StatsCluster *self, gint type, StatsClusterLabel *label)
{
  if (!self->counter_group.get_type_label)
    return FALSE;

  return self->counter_group.get_type_label(&self->counter_group, self, type, label);
}

static inline void
stats_cluster_get_type_formatting(StatsCluster *self, gint type,
                                  StatsClusterUnit *stored_unit)
{
  *stored_unit = self->key.formatting.stored_unit;

  if (self->counter_group.get_type_formatting)
    self->counter_group.get_type_formatting(&self->counter_group, self, type, stored_unit);
}

static inline gsize
stats_cluster_get_type_value(StatsCluster *self, gint type)
{
  if (self->counter_group.get_type_value)
    return self->counter_group.get_type_value(&self->counter_group, self, type);

  return stats_counter_get(&self->counter_group.counters[type]);
}

static inline const gchar *
stats_cluster_get_type_name_suffix(StatsCluster *self, gint type)
{
  if (!self->counter_group.get_type_name_suffix)
    return NULL;

  return self->counter_group.get_type_name_suffix(&self->counter_group, self, type);
}

StatsCluster *stats_cluster_new(const StatsClusterKey *key);
StatsCluster *stats_cluster_dynamic_new(const StatsClusterKey *key);
void stats_cluster_free(StatsCluster *self);

void stats_cluster_key_set(StatsClusterKey *self, const gchar *name, StatsClusterLabel *labels, gsize labels_len,
                           StatsCounterGroupInit counter_group_ctor);
void stats_cluster_key_legacy_set(StatsClusterKey *self, guint16 component, const gchar *id, const gchar *instance,
                                  StatsCounterGroupInit counter_group_ctor);
void stats_cluster_key_add_legacy_alias(StatsClusterKey *self, guint16 component, const gchar *id,
                                        const gchar *instance,
                                        StatsCounterGroupInit counter_group_ctor);

static inline gboolean
stats_cluster_key_is_legacy(const StatsClusterKey *self)
{
  return self->legacy.set;
}
static inline gboolean
stats_cluster_key_legacy_id_equal(const StatsClusterKey *self, const gchar *id)
{
  return g_strcmp0(self->legacy.id, id) == 0;
}

#endif
