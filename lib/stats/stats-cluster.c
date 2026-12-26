/*
 * Copyright (c) 2002-2013 Balabit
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
#include "stats/stats-cluster.h"
#include "stats/stats-registry.h"
#include "mainloop.h"
#include "str-utils.h"

#include <assert.h>
#include <string.h>

GPtrArray *stats_types;

void
stats_cluster_init(void)
{
  g_assert(!stats_types);
  stats_types = g_ptr_array_new_with_free_func(g_free);

  g_assert(stats_register_type("none") == 0);
  g_assert(stats_register_type("group") == SCS_GROUP);
  g_assert(stats_register_type("global") == SCS_GLOBAL);
  g_assert(stats_register_type("center") == SCS_CENTER);
  g_assert(stats_register_type("host") == SCS_HOST);
  g_assert(stats_register_type("sender") == SCS_SENDER);
  g_assert(stats_register_type("program") == SCS_PROGRAM);
  g_assert(stats_register_type("severity") == SCS_SEVERITY);
  g_assert(stats_register_type("facility") == SCS_FACILITY);
  g_assert(stats_register_type("tag") == SCS_TAG);
  g_assert(stats_register_type("filter") == SCS_FILTER);
  g_assert(stats_register_type("parser") == SCS_PARSER);
}

gboolean
_types_equal(const gchar *a, const gchar *b)
{
  return !strcmp(a, b);
};

guint
stats_register_type(const gchar *type_name)
{
  main_loop_assert_main_thread();
  guint index_ = 0;
  gboolean result = g_ptr_array_find_with_equal_func(stats_types, type_name, (GEqualFunc)_types_equal, &index_);
  if (result)
    return index_;

  g_ptr_array_add(stats_types, g_strdup(type_name));

  guint registered_number = stats_types->len - 1;
  g_assert(registered_number <= SCS_SOURCE_MASK);
  return registered_number;
};

void
stats_cluster_deinit(void)
{
  g_ptr_array_free(stats_types, TRUE);
  stats_types = NULL;
}

void
stats_cluster_key_add_unit(StatsClusterKey *key, StatsClusterUnit stored_unit)
{
  key->formatting.stored_unit = stored_unit;
}

gboolean
stats_cluster_key_labels_equal(StatsClusterLabel *l1, gsize l1_len, StatsClusterLabel *l2, gsize l2_len)
{
  if (l1_len != l2_len)
    return FALSE;

  for (gsize i = 0; i < l1_len; ++i)
    {
      if (!strn_eq_strn(l1[i].name, l1[i].name_len, l2[i].name, l2[i].name_len) ||
          !strn_eq_strn(l1[i].value, l1[i].value_len, l2[i].value, l2[i].value_len))
        return FALSE;
    }

  return TRUE;
}

/* sorts by name, stable: a binary insertion sort, the arrays are short (a
 * few dozen labels at most) and this way sorting allocates nothing */
void
stats_cluster_labels_sort(StatsClusterLabel *labels, gsize labels_len)
{
  for (gsize i = 1; i < labels_len; i++)
    {
      StatsClusterLabel label = labels[i];

      /* the first position whose name sorts after label's: equal names keep
       * their order */
      gsize lo = 0, hi = i;
      while (lo < hi)
        {
          gsize mid = lo + (hi - lo) / 2;
          if (stats_cluster_label_name_cmp(&labels[mid], &label) <= 0)
            lo = mid + 1;
          else
            hi = mid;
        }

      if (lo == i)
        continue;
      memmove(&labels[lo + 1], &labels[lo], (i - lo) * sizeof(labels[0]));
      labels[lo] = label;
    }
}

/*
 * The labels are packed as one block: for each label the length of its
 * name, the name, the length of its value and the value.  The lengths make
 * it unambiguous, so two label arrays give equal blocks if and only if
 * stats_cluster_key_labels_equal() finds them equal (a NULL and an empty
 * value are both of length 0 there too).
 *
 * A length below 255 is one byte, most label names and values are short.
 * A longer one is 255 followed by the length in four bytes.  The block
 * lives in memory only, those four bytes are in host byte order.
 */
#define LABELS_BLOB_LONG_LEN 255

static inline gsize
_packed_len_size(guint32 len)
{
  return len < LABELS_BLOB_LONG_LEN ? 1 : 1 + sizeof(len);
}

static inline gchar *
_pack_bytes(gchar *dst, const gchar *src, guint32 len)
{
  if (len < LABELS_BLOB_LONG_LEN)
    {
      *dst++ = (gchar) len;
    }
  else
    {
      *dst++ = (gchar) LABELS_BLOB_LONG_LEN;
      memcpy(dst, &len, sizeof(len));
      dst += sizeof(len);
    }

  /* a missing value is NULL, which memcpy() must not get even for 0 bytes */
  if (len)
    memcpy(dst, src, len);
  return dst + len;
}

gsize
stats_cluster_labels_packed_size(const StatsClusterLabel *labels, gsize labels_len)
{
  gsize size = 0;
  for (gsize i = 0; i < labels_len; ++i)
    size += _packed_len_size(labels[i].name_len) + labels[i].name_len
            + _packed_len_size(labels[i].value_len) + labels[i].value_len;
  return size;
}

/* @dst has room for stats_cluster_labels_packed_size() bytes */
void
stats_cluster_labels_pack_to(const StatsClusterLabel *labels, gsize labels_len, gchar *dst)
{
  for (gsize i = 0; i < labels_len; ++i)
    {
      dst = _pack_bytes(dst, labels[i].name, labels[i].name_len);
      dst = _pack_bytes(dst, labels[i].value, labels[i].value_len);
    }
}

void
stats_cluster_labels_pack(const StatsClusterLabel *labels, gsize labels_len, GString *blob)
{
  gsize start = blob->len;
  g_string_set_size(blob, start + stats_cluster_labels_packed_size(labels, labels_len));
  stats_cluster_labels_pack_to(labels, labels_len, blob->str + start);
}

/* a multiplicative hash, eight bytes at a time */
guint
stats_cluster_labels_blob_hash(const gchar *data, gsize len)
{
  const guint64 k = G_GUINT64_CONSTANT(0x9E3779B97F4A7C15);
  guint64 h = G_GUINT64_CONSTANT(0xCBF29CE484222325) ^ (len * k);
  guint64 w;

  for (; len >= sizeof(w); data += sizeof(w), len -= sizeof(w))
    {
      memcpy(&w, data, sizeof(w));
      h = (h ^ w) * k;
      h ^= h >> 29;
    }
  if (len > 0)
    {
      w = 0;
      memcpy(&w, data, len);
      h = (h ^ w) * k;
      h ^= h >> 29;
    }

  h *= G_GUINT64_CONSTANT(0xBF58476D1CE4E5B9);
  return (guint) (h ^ (h >> 32));
}

/* @data is borrowed */
void
stats_cluster_labels_blob_init(StatsClusterLabelsBlob *self, const gchar *data, gsize len)
{
  self->data = data;
  self->len = len;
  self->hash = stats_cluster_labels_blob_hash(data, len);
}

/* @blob is borrowed, it has to match the labels of @self */
void
stats_cluster_key_set_labels_blob(StatsClusterKey *self, const StatsClusterLabelsBlob *blob)
{
  self->labels_blob = *blob;
}

/* the most a key without a block packs its labels into on the stack to hash
 * them, a larger block goes to the heap */
#define LABELS_HASH_MAX_STACK_SIZE 4096

static guint
_labels_hash(const StatsClusterKey *self)
{
  if (self->labels_blob.data)
    return self->labels_blob.hash;

  gsize size = stats_cluster_labels_packed_size(self->labels, self->labels_len);
  gboolean on_heap = size > LABELS_HASH_MAX_STACK_SIZE;
  gchar *blob = on_heap ? g_malloc(size) : g_alloca(size);

  stats_cluster_labels_pack_to(self->labels, self->labels_len, blob);
  guint hash = stats_cluster_labels_blob_hash(blob, size);

  if (on_heap)
    g_free(blob);
  return hash;
}

static gboolean
_labels_equal(const StatsClusterKey *key1, const StatsClusterKey *key2)
{
  if (key1->labels_blob.data && key2->labels_blob.data)
    return key1->labels_blob.hash == key2->labels_blob.hash
           && key1->labels_blob.len == key2->labels_blob.len
           && memcmp(key1->labels_blob.data, key2->labels_blob.data, key1->labels_blob.len) == 0;

  return stats_cluster_key_labels_equal(key1->labels, key1->labels_len, key2->labels, key2->labels_len);
}

/* g_strndup() would stop at an embedded NUL */
static gchar *
_clone_label_str(const gchar *str, gsize len)
{
  if (!str)
    return NULL;

  gchar *cloned = g_malloc(len + 1);
  memcpy(cloned, str, len);
  cloned[len] = '\0';
  return cloned;
}

StatsClusterLabel *
stats_cluster_key_labels_clone(StatsClusterLabel *labels, gsize labels_len)
{
  StatsClusterLabel *cloned = g_new(StatsClusterLabel, labels_len);

  for (gsize i = 0; i < labels_len; ++i)
    {
      StatsClusterLabel *label = &labels[i];
      g_assert(label->name);

      cloned[i] = stats_cluster_label_len(_clone_label_str(label->name, label->name_len), label->name_len,
                                          _clone_label_str(label->value, label->value_len), label->value_len);
    }

  return cloned;
}

void
stats_cluster_key_labels_free(StatsClusterLabel *labels, gsize labels_len)
{
  for (gsize i = 0; i < labels_len; ++i)
    {
      g_free((gchar *) labels[i].name);
      g_free((gchar *) labels[i].value);
    }

  g_free(labels);
}

StatsClusterKey *
stats_cluster_key_clone(StatsClusterKey *dst, const StatsClusterKey *src)
{
  dst->name = g_strdup(src->name);
  dst->labels = stats_cluster_key_labels_clone(src->labels, src->labels_len);
  dst->labels_len = src->labels_len;

  /* a cloned key always has its own block: it is the one stored in the hash
   * tables, so every lookup that brings a block compares with a memcmp() */
  if (src->labels_blob.data)
    {
      dst->labels_blob = src->labels_blob;
      dst->labels_blob.data = g_memdup2(src->labels_blob.data, src->labels_blob.len ? : 1);
    }
  else
    {
      gsize size = stats_cluster_labels_packed_size(src->labels, src->labels_len);
      gchar *blob = g_malloc(size ? : 1);
      stats_cluster_labels_pack_to(src->labels, src->labels_len, blob);
      stats_cluster_labels_blob_init(&dst->labels_blob, blob, size);
    }

  dst->formatting = src->formatting;

  dst->legacy.id = g_strdup(src->legacy.id ? : "");
  dst->legacy.component = src->legacy.component;
  dst->legacy.instance = g_strdup(src->legacy.instance ? : "");
  dst->legacy.set = src->legacy.set;

  if (src->counter_group_init.clone)
    src->counter_group_init.clone(&dst->counter_group_init, &src->counter_group_init);
  else
    dst->counter_group_init = src->counter_group_init;

  return dst;
}

void
stats_cluster_key_set(StatsClusterKey *self, const gchar *name, StatsClusterLabel *labels, gsize labels_len,
                      StatsCounterGroupInit counter_group_init)
{
  *self = (StatsClusterKey)
  {
    0
  };
  self->name = name;
  self->labels = labels;
  self->labels_len = labels_len;
  self->counter_group_init = counter_group_init;
}

static inline void
_legacy_set(StatsClusterKey *self, guint16 component, const gchar *id, const gchar *instance,
            StatsCounterGroupInit counter_group_init)
{
  self->legacy.id = (id?id:"");
  self->legacy.component = component;
  self->legacy.instance = (instance?instance:"");
  self->legacy.set = 1;
  self->counter_group_init = counter_group_init;
}

void
stats_cluster_key_legacy_set(StatsClusterKey *self, guint16 component, const gchar *id, const gchar *instance,
                             StatsCounterGroupInit counter_group_ctor)
{
  *self = (StatsClusterKey)
  {
    0
  };
  _legacy_set(self, component, id, instance, counter_group_ctor);
}

void
stats_cluster_key_add_legacy_alias(StatsClusterKey *self, guint16 component, const gchar *id, const gchar *instance,
                                   StatsCounterGroupInit counter_group_ctor)
{
  _legacy_set(self, component, id, instance, counter_group_ctor);
}

void
stats_cluster_key_cloned_free(StatsClusterKey *self)
{
  g_free((gchar *)(self->name));
  stats_cluster_key_labels_free(self->labels, self->labels_len);
  g_free((gchar *)(self->labels_blob.data));

  g_free((gchar *)(self->legacy.id));
  g_free((gchar *)(self->legacy.instance));

  if (self->counter_group_init.cloned_free)
    self->counter_group_init.cloned_free(&self->counter_group_init);
}

void
stats_cluster_key_free(StatsClusterKey *self)
{
  if (self)
    {
      stats_cluster_key_cloned_free(self);
      g_free(self);
    }
}

void
stats_cluster_foreach_counter(StatsCluster *self, StatsForeachCounterFunc func, gpointer user_data)
{
  gint type;

  for (type = 0; type < self->counter_group.capacity; type++)
    {
      StatsCounterItem *counter = stats_cluster_get_counter(self, type);
      if (counter)
        func(self, type, counter, user_data);
    }
}

const gchar *
stats_cluster_get_type_name(StatsCluster *self, gint type)
{
  if (type < self->counter_group.capacity)
    return self->counter_group.counter_names[type];

  return "";
}

static const gchar *
_get_module_name(gint source)
{
  gint type = source & SCS_SOURCE_MASK;
  g_assert(type < stats_types->len);
  return g_ptr_array_index(stats_types, type);
}

static const gchar *
_get_component_prefix(gint source)
{
  return (source & SCS_SOURCE ? "src." : (source & SCS_DESTINATION ? "dst." : ""));
}

/* buf is a scratch area which is not always used, the return value is
 * either a locally managed string or points to @buf.  */
const gchar *
stats_cluster_get_component_name(StatsCluster *self, gchar *buf, gsize buf_len)
{
  if ((self->key.legacy.component & SCS_SOURCE_MASK) == SCS_GROUP)
    {
      if (self->key.legacy.component & SCS_SOURCE)
        return "source";
      else if (self->key.legacy.component & SCS_DESTINATION)
        return "destination";
      else
        g_assert_not_reached();
    }
  else
    {
      g_snprintf(buf, buf_len, "%s%s",
                 _get_component_prefix(self->key.legacy.component),
                 _get_module_name(self->key.legacy.component));
      return buf;
    }
}

gboolean
stats_counter_group_init_equals(const StatsCounterGroupInit *self, const StatsCounterGroupInit *other)
{
  if (!self || !other)
    return FALSE;

  if (self == other)
    return TRUE;

  if (self->equals)
    return self->equals(self, other);

  return (self->init == other->init) && (self->counter.names == other->counter.names);
}

gboolean
stats_cluster_key_equal(const StatsClusterKey *key1, const StatsClusterKey *key2)
{
  if (stats_cluster_key_is_legacy(key1) != stats_cluster_key_is_legacy(key2))
    return FALSE;

  if (stats_cluster_key_is_legacy(key1))
    {
      return key1->legacy.component == key2->legacy.component
             && strcmp(key1->legacy.id, key2->legacy.id) == 0
             && strcmp(key1->legacy.instance, key2->legacy.instance) == 0
             && stats_counter_group_init_equals(&key1->counter_group_init, &key2->counter_group_init);
    }

  return strcmp(key1->name, key2->name) == 0
         && _labels_equal(key1, key2)
         && stats_counter_group_init_equals(&key1->counter_group_init, &key2->counter_group_init);
}

guint
stats_cluster_key_hash(const StatsClusterKey *self)
{
  if (stats_cluster_key_is_legacy(self))
    return g_str_hash(self->legacy.id) + g_str_hash(self->legacy.instance) + self->legacy.component;

  return g_str_hash(self->name) + _labels_hash(self);
}

StatsCounterItem *
stats_cluster_track_counter(StatsCluster *self, gint type)
{
  gint type_mask = 1 << type;

  g_assert(is_stats_locked());
  g_assert(type < self->counter_group.capacity);

  self->live_mask |= type_mask;
  self->use_count++;
  return &self->counter_group.counters[type];
}

StatsCounterItem *
stats_cluster_get_counter(StatsCluster *self, gint type)
{
  gint type_mask = 1 << type;

  g_assert(type < self->counter_group.capacity);

  if (!(self->live_mask & type_mask))
    return NULL;

  return &self->counter_group.counters[type];
}

void
stats_cluster_untrack_counter(StatsCluster *self, gint type, StatsCounterItem **counter)
{
  g_assert(is_stats_locked());
  g_assert(self && (self->live_mask & (1 << type)) && &self->counter_group.counters[type] == (*counter));
  g_assert(self->use_count > 0);
  self->use_count--;

  if (self->use_count == 0 && (*counter)->external)
    {
      stats_counter_clear(*counter);
      gint type_mask = 1 << type;
      self->live_mask &= ~type_mask;
    }

  *counter = NULL;
}

static inline void
_reset_counter_if_needed(StatsCluster *sc, gint type, StatsCounterItem *counter, gpointer user_data)
{
  if (!stats_cluster_key_is_legacy(&sc->key))
    return;

  switch (type)
    {
    case SC_TYPE_QUEUED:
      return;
    default:
      if (strcmp(stats_cluster_get_type_name(sc, type), "memory_usage") == 0 ||
          (strcmp(stats_cluster_get_type_name(sc, type), "value") == 0 &&
           stats_cluster_key_legacy_id_equal(&sc->key, "msg_allocated_bytes"))
         )
        return;
    }

  stats_counter_set(counter, 0);
}

void
stats_cluster_reset_counter_if_needed(StatsCluster *sc, StatsCounterItem *counter)
{
  _reset_counter_if_needed(sc, counter->type, counter, NULL);
}

static gchar *
_stats_build_query_key(StatsCluster *self)
{
  GString *key = g_string_new("");
  gchar buffer[64] = {0};
  const gchar *component_name = stats_cluster_get_component_name(self, buffer, sizeof(buffer));

  g_string_append(key, component_name);

  if (self->key.legacy.id && self->key.legacy.id[0])
    {
      g_string_append_printf(key, ".%s", self->key.legacy.id);
    }
  if (self->key.legacy.instance && self->key.legacy.instance[0])
    {
      g_string_append_printf(key, ".%s", self->key.legacy.instance);
    }

  return g_string_free(key, FALSE);
}

gboolean
stats_cluster_is_alive(StatsCluster *self, gint type)
{
  g_assert(type < self->counter_group.capacity);

  return !!((1<<type) & self->live_mask);
}

StatsCluster *
stats_cluster_new(const StatsClusterKey *key)
{
  guint16 capacity = key->counter_group_init.capacity;

  g_assert(capacity > 0 && capacity <= sizeof(((StatsCluster *) NULL)->live_mask) * 8);

  StatsCluster *self = g_malloc0(sizeof(StatsCluster) + capacity * sizeof(StatsCounterItem));
  for (gint type = 0; type < capacity; type++)
    self->counters[type].type = type;

  stats_cluster_key_clone(&self->key, key);
  self->use_count = 0;
  self->query_key = _stats_build_query_key(self);
  self->counter_group.counters = self->counters;
  self->counter_group.capacity = capacity;
  key->counter_group_init.init(&self->key.counter_group_init, &self->counter_group);
  return self;
}

StatsCluster *
stats_cluster_dynamic_new(const StatsClusterKey *key)
{
  StatsCluster *sc = stats_cluster_new(key);
  sc->dynamic = TRUE;

  return sc;
}

void
stats_counter_group_free(StatsCounterGroup *self)
{
  if (self->free_fn)
    self->free_fn(self);
}


static void
stats_cluster_free_counter(StatsCluster *self, gint type, StatsCounterItem *item, gpointer user_data)
{
  stats_counter_clear(item);
}

void
stats_cluster_free(StatsCluster *self)
{
  stats_cluster_foreach_counter(self, stats_cluster_free_counter, NULL);
  stats_cluster_key_cloned_free(&self->key);
  g_free(self->query_key);
  stats_counter_group_free(&self->counter_group);
  g_free(self);
}
