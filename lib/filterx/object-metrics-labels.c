/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2024 Attila Szakacs <attila.szakacs@axoflow.com>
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

#include "object-metrics-labels.h"
#include "filterx-mapping.h"
#include "object-string.h"
#include "object-primitive.h"
#include "object-extractor.h"
#include "filterx-eval.h"
#include "stats/stats-prometheus.h"
#include "stats/stats-cluster.h"
#include "scratch-buffers.h"

#include <string.h>

#define METRICS_LABELS_USAGE "Usage: metrics_labels() or metrics_labels({...}})"
#define DEDUP_METRICS_LABELS_USAGE "Usage: dedup_metrics_labels(my_metrics_labels)"

typedef struct _FilterXObjectMetricsLabels
{
  FILTERX_MUTABLE_OBJECT_HEADER
  {
    FilterXMapping super;
    GArray *labels;
    GPtrArray *objects;
    /* labels are sorted, and blob holds them serialized, with blob_hash */
    gboolean sorted;
    gboolean deduped;
    GString *blob;
    guint blob_hash;
  }
  FILTERX_MUTABLE_OBJECT_TAILER;
} FilterXObjectMetricsLabels;

G_STATIC_ASSERT(sizeof(FilterXObjectMetricsLabels) == sizeof(FilterXMutableObject));

static gboolean
_truthy(FilterXObject *s)
{
  return TRUE;
}

static gboolean
_marshal(FilterXObject *s, GString *repr, LogMessageValueType *t)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  stats_prometheus_format_labels_append((StatsClusterLabel *) self->labels->data, self->labels->len, repr);
  if (t)
    *t = LM_VT_STRING;
  return TRUE;
}

static gboolean
_repr(FilterXObject *s, GString *repr)
{
  g_string_append(repr, "metrics_labels('");
  _marshal(s, repr, NULL);
  g_string_append(repr, "')");
  return TRUE;
}

static gboolean
_len(FilterXObject *s, guint64 *len)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  *len = self->labels->len;
  return TRUE;
}

static FilterXObject *
_get_subscript(FilterXObject *s, FilterXObject *key)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  const gchar *key_str;
  gsize key_len;
  const gchar *error;
  if (!filterx_mapping_normalize_key_as_string(key, &key_str, &key_len, &error))
    {
      filterx_eval_push_error(error, key);
      return NULL;
    }

  for (gssize i = (gssize)(self->labels->len) - 1; i >= 0; i--)
    {
      StatsClusterLabel *label = &g_array_index(self->labels, StatsClusterLabel, i);
      if (label->name_len == key_len && strncmp(label->name, key_str, key_len) == 0)
        return filterx_string_new(label->value, label->value_len);
    }

  return NULL;
}

static FilterXObject *
_obj_to_string(FilterXObject *obj, const gchar **str, gsize *len)
{
  if (filterx_object_extract_string_ref(obj, str, len))
    return filterx_object_ref(obj);

  GString *buf = scratch_buffers_alloc();
  FilterXObject *result = NULL;
  if (filterx_object_str(obj, buf))
    {
      result = filterx_string_new(buf->str, buf->len);
      *str = filterx_string_get_value_ref(result, len);
    }

  return result;
}

/* @str/@len point into @obj on entry, and into the returned child on exit */
static FilterXObject *
_ref_string_as_child(FilterXObject *obj, const gchar **str, gsize *len)
{
  FilterXObject *child = filterx_object_ref_as_child(obj);

  if (child != obj && !filterx_object_extract_string_ref(child, str, len))
    g_assert_not_reached();
  return child;
}

static gboolean
_set_subscript(FilterXObject *s, FilterXObject *key, FilterXObject **new_value)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  const gchar *key_str;
  gsize key_len;
  const gchar *error;
  if (!filterx_mapping_normalize_key_as_string(key, &key_str, &key_len, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  if (filterx_object_is_type(*new_value, &FILTERX_TYPE_NAME(null)))
    return TRUE;

  ScratchBuffersMarker marker;
  scratch_buffers_mark(&marker);

  const gchar *value_str;
  gsize value_len = 0;
  FilterXObject *value = _obj_to_string(*new_value, &value_str, &value_len);
  if (!value)
    return FALSE;

  if (value_len == 0)
    {
      filterx_object_unref(value);
      return TRUE;
    }

  /* the label borrows key_str/value_str from the objects kept in
   * self->objects, so those are children of ours, the same rules apply as
   * for any container (see filterx_object_assert_child_storable() and
   * filterx_object_ref_as_child()) */
  FilterXObject *stored_key = _ref_string_as_child(key, &key_str, &key_len);
  FilterXObject *stored_value = _ref_string_as_child(value, &value_str, &value_len);
  filterx_object_unref(value);
  filterx_object_assert_child_storable(s, stored_key);
  filterx_object_assert_child_storable(s, stored_value);

  g_array_set_size(self->labels, self->labels->len + 1);
  StatsClusterLabel *label = &g_array_index(self->labels, StatsClusterLabel, self->labels->len-1);
  *label = stats_cluster_label_len(key_str, key_len, value_str, value_len);

  g_ptr_array_add(self->objects, stored_key);
  g_ptr_array_add(self->objects, stored_value);

  self->sorted = FALSE;
  self->deduped = FALSE;

  scratch_buffers_reclaim_marked(marker);
  return TRUE;
}

static gboolean
_is_key_set(FilterXObject *s, FilterXObject *key)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  const gchar *key_str;
  gsize key_len;
  const gchar *error;
  if (!filterx_mapping_normalize_key_as_string(key, &key_str, &key_len, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  for (gssize i = (gssize)(self->labels->len) - 1; i >= 0; i--)
    {
      StatsClusterLabel *label = &g_array_index(self->labels, StatsClusterLabel, i);
      if (label->name_len == key_len && strncmp(label->name, key_str, key_len) == 0)
        return TRUE;
    }

  return FALSE;
}

static gboolean
_unset_key(FilterXObject *s, FilterXObject *key)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  const gchar *key_str;
  gsize key_len;
  const gchar *error;
  if (!filterx_mapping_normalize_key_as_string(key, &key_str, &key_len, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  for (gssize i = (gssize)(self->labels->len) - 1; i >= 0; i--)
    {
      StatsClusterLabel *label = &g_array_index(self->labels, StatsClusterLabel, i);
      if (label->name_len == key_len && strncmp(label->name, key_str, key_len) == 0)
        {
          g_array_remove_index(self->labels, i);
          self->sorted = FALSE;
        }
    }

  return TRUE;
}

static gboolean
_iter(FilterXObject *s, FilterXObjectIterFunc func, gpointer user_data)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  for (guint i = 0; i < self->labels->len; i++)
    {
      StatsClusterLabel *label = &g_array_index(self->labels, StatsClusterLabel, i);

      FILTERX_STRING_DECLARE_ON_STACK(name, label->name, label->name_len);
      FILTERX_STRING_DECLARE_ON_STACK(value, label->value, label->value_len);

      gboolean success = func(name, value, user_data);

      FILTERX_STRING_CLEAR_FROM_STACK(name);
      FILTERX_STRING_CLEAR_FROM_STACK(value);

      if (!success)
        return FALSE;
    }

  return TRUE;
}

/* A real copy.  The labels borrow their bytes from the objects in
 * self->objects, so sharing those (as a shallow copy would) would leave the
 * clone depending on the original's storage: the allocator, the message,
 * whatever the originals happened to borrow from.  Re-create every name and
 * value as a string of the clone's own instead -- filterx_object_dup() is
 * expected to hand back an independent object, that is what the retain
 * machinery builds on. */
static FilterXObject *
_clone(FilterXObject *s)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  FilterXObjectMetricsLabels *cloned = \
                                       (FilterXObjectMetricsLabels *) filterx_object_metrics_labels_new(self->labels->len);

  g_array_set_size(cloned->labels, self->labels->len);
  for (guint i = 0; i < self->labels->len; i++)
    {
      StatsClusterLabel *label = &g_array_index(self->labels, StatsClusterLabel, i);
      StatsClusterLabel *cloned_label = &g_array_index(cloned->labels, StatsClusterLabel, i);

      FilterXObject *name = filterx_string_new(label->name, label->name_len);
      FilterXObject *value = filterx_string_new(label->value, label->value_len);
      gsize name_len, value_len;
      const gchar *name_str = filterx_string_get_value_ref(name, &name_len);
      const gchar *value_str = filterx_string_get_value_ref(value, &value_len);

      *cloned_label = stats_cluster_label_len(name_str, name_len, value_str, value_len);
      g_ptr_array_add(cloned->objects, name);
      g_ptr_array_add(cloned->objects, value);
    }

  return &cloned->super.super;
}


static void
_free(FilterXObject *s)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  g_array_free(self->labels, TRUE);
  g_ptr_array_unref(self->objects);
  if (self->blob)
    g_string_free(self->blob, TRUE);
  filterx_object_free_method(s);
}

static void
_dedup(FilterXObjectMetricsLabels *self)
{
  GHashTable *labels_map = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, NULL);

  /* NOTE: nul terminated labels are stored on the stack if they are not NUL
   * terminated originally, but this is not a problem, the hash table is
   * only used locally.
   */
  for (guint i = 0; i < self->labels->len; i++)
    {
      StatsClusterLabel *label = &g_array_index(self->labels, StatsClusterLabel, i);

      const gchar *label_name = label->name;
      APPEND_ZERO(label_name, label_name, label->name_len);
      g_hash_table_replace(labels_map, (gpointer) label_name, label);
    }

  /* the values of labels_map point into self->labels: collect the result
   * into a new array, appending to self->labels would overwrite labels
   * that are still to be read */
  GArray *deduped = g_array_sized_new(FALSE, FALSE, sizeof(StatsClusterLabel), g_hash_table_size(labels_map));

  GHashTableIter iter;
  g_hash_table_iter_init(&iter, labels_map);

  gpointer k, v;
  while (g_hash_table_iter_next(&iter, &k, &v))
    {
      StatsClusterLabel *label = v;
      g_array_append_val(deduped, *label);
    }

  g_array_free(self->labels, TRUE);
  self->labels = deduped;

  self->deduped = TRUE;
  /* the hash table returned them in its own order */
  self->sorted = FALSE;

  g_hash_table_unref(labels_map);
}

/* sorts the labels and serializes them into the blob, once for any number
 * of lookups (e.g.  update_metric() calls with the same labels) */
static void
_sort(FilterXObjectMetricsLabels *self)
{
  if (self->sorted)
    return;

  stats_cluster_labels_sort((StatsClusterLabel *) self->labels->data, self->labels->len);

  if (!self->blob)
    self->blob = g_string_sized_new(256);
  g_string_truncate(self->blob, 0);
  stats_cluster_labels_serialize((StatsClusterLabel *) self->labels->data, self->labels->len, self->blob);
  self->blob_hash = stats_cluster_labels_blob_hash(self->blob->str, self->blob->len);

  self->sorted = TRUE;
}

StatsClusterLabel *
filterx_object_metrics_labels_get_value_ref(FilterXObject *s, gsize *len)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _sort(self);

  *len = self->labels->len;
  return (StatsClusterLabel *) self->labels->data;
}

/* the labels of filterx_object_metrics_labels_get_value_ref() as a single
 * block, valid until the object changes */
void
filterx_object_metrics_labels_get_blob(FilterXObject *s, StatsClusterLabelsBlob *blob)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _sort(self);

  blob->data = self->blob->str;
  blob->len = self->blob->len;
  blob->hash = self->blob_hash;
}

FilterXObject *
filterx_object_metrics_labels_new(guint reserved_size)
{
  FilterXObjectMetricsLabels *self = filterx_new_object(FilterXObjectMetricsLabels);
  filterx_mapping_init_instance(&self->super, &FILTERX_TYPE_NAME(metrics_labels));

  self->labels = g_array_sized_new(FALSE, FALSE, sizeof(StatsClusterLabel), reserved_size);
  self->objects = g_ptr_array_new_full(2 * reserved_size, (GDestroyNotify) filterx_object_unref);

  return &self->super.super;
}

FilterXObject *
filterx_simple_function_metrics_labels(FilterXExpr *s, FilterXObject *args[], gsize args_len)
{
  if (!args || !args_len)
    return filterx_object_metrics_labels_new(16);

  if (args_len != 1)
    {
      filterx_simple_function_argument_error(s, "unexpected number of arguments. "
                                             METRICS_LABELS_USAGE);
      return NULL;
    }

  FilterXObject *obj = args[0];
  FilterXObject *typed_obj = filterx_ref_unwrap_ro(obj);

  if (filterx_object_is_type(typed_obj, &FILTERX_TYPE_NAME(metrics_labels)))
    return filterx_object_ref(obj);

  if (!filterx_object_is_type(typed_obj, &FILTERX_TYPE_NAME(mapping)))
    {
      filterx_simple_function_argument_error(s, "unexpected type of argument. "
                                             METRICS_LABELS_USAGE);
      return NULL;
    }

  guint64 len;
  g_assert(filterx_object_len(typed_obj, &len));
  FilterXObject *metrics_labels = filterx_object_metrics_labels_new(MIN(len, (guint64) G_MAXUINT));

  if (!filterx_mapping_merge(metrics_labels, typed_obj))
    {
      filterx_object_unref(metrics_labels);
      filterx_simple_function_argument_error(s, "failed to cast dict into metrics_labels. "
                                             METRICS_LABELS_USAGE);
      return NULL;
    }

  return metrics_labels;
}

static FilterXObject *
_dedup_extract_obj_arg(FilterXExpr *s, FilterXObject *args[], gsize args_len)
{
  if (!args || args_len != 1)
    {
      filterx_simple_function_argument_error(s, "unexpected number of arguments. "
                                             DEDUP_METRICS_LABELS_USAGE);
      return NULL;
    }

  FilterXObject *obj = args[0];
  FilterXObject *typed_obj = filterx_ref_unwrap_ro(obj);
  if (!filterx_object_is_type(typed_obj, &FILTERX_TYPE_NAME(metrics_labels)))
    {
      filterx_simple_function_argument_error(s, "unexpected argument type. "
                                             DEDUP_METRICS_LABELS_USAGE);
      return NULL;
    }

  return obj;
}

FilterXObject *
filterx_simple_function_dedup_metrics_labels(FilterXExpr *s, FilterXObject *args[], gsize args_len)
{
  FilterXObject *obj = _dedup_extract_obj_arg(s, args, args_len);
  if (!obj)
    return NULL;

  FilterXObjectMetricsLabels *typed_obj = (FilterXObjectMetricsLabels *) filterx_ref_unwrap_ro(obj);
  if (typed_obj->deduped)
    return filterx_boolean_new(TRUE);

  typed_obj = (FilterXObjectMetricsLabels *) filterx_ref_unwrap_rw(obj);
  _dedup(typed_obj);
  return filterx_boolean_new(TRUE);
}

FILTERX_DEFINE_TYPE(metrics_labels, FILTERX_TYPE_NAME(mapping),
                    .is_mutable = TRUE,
                    .truthy = _truthy,
                    .marshal = _marshal,
                    .repr = _repr,
                    .clone = _clone,
                    .get_subscript = _get_subscript,
                    .set_subscript = _set_subscript,
                    .is_key_set = _is_key_set,
                    .unset_key = _unset_key,
                    .iter = _iter,
                    .len = _len,
                    .free_fn = _free,
                   );
