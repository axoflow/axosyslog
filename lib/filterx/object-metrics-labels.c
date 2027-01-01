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
#include "filterx-allocator.h"
#include "filterx-private.h"
#include "stats/stats-prometheus.h"
#include "stats/stats-cluster.h"
#include "scratch-buffers.h"

#include <string.h>

#define METRICS_LABELS_USAGE "Usage: metrics_labels() or metrics_labels({...}})"
#define DEDUP_METRICS_LABELS_USAGE "Usage: dedup_metrics_labels(my_metrics_labels)"

/* The labels borrow their names and values from the string objects in
 * objects[], which hold a reference each.  A label that is removed (unset,
 * dedup, an empty value dropped) leaves its objects behind, they are
 * released when objects[] fills up, see _release_unused_objects(). */
typedef struct _FilterXMetricsLabelsStorage
{
  StatsClusterLabel labels[FILTERX_METRICS_LABELS_MAX];
  FilterXObject *objects[2 * FILTERX_METRICS_LABELS_MAX];
} FilterXMetricsLabelsStorage;

typedef struct _FilterXObjectMetricsLabels
{
  FILTERX_MUTABLE_OBJECT_HEADER
  {
    FilterXMapping super;
    guint8 len;
    guint8 objects_len;
    /* A label with an empty value records that a null or empty value was
     * set: it masks the earlier values of its name in dedup, which every
     * read does first, see _dedup().  deduped: the labels are sorted,
     * deduped and have no empty values.  packed: blob holds them packed,
     * with blob_hash. */
    gboolean deduped;
    gboolean packed;
    GString *blob;
    guint blob_hash;
  }
  FILTERX_MUTABLE_OBJECT_TAILER;
} FilterXObjectMetricsLabels;

G_STATIC_ASSERT(sizeof(FilterXObjectMetricsLabels) == sizeof(FilterXMutableObject));

/* the storage does not fit the fixed layout of a mutable object, it follows
 * it in the same allocation, see filterx_object_metrics_labels_new() */
static inline FilterXMetricsLabelsStorage *
_storage(FilterXObjectMetricsLabels *self)
{
  return (FilterXMetricsLabelsStorage *) (self + 1);
}

static gboolean
_truthy(FilterXObject *s)
{
  return TRUE;
}

/* Sorts the labels and keeps the last value of each name.  Every read does
 * this first, so only repr() shows the labels as they were set.  It changes
 * the object even when it is read through a read-only reference, which is
 * fine: the labels mean the same before and after.  A frozen object is
 * shared between threads, so it is deduped when it is frozen, a read never
 * changes it, see _freeze().  The sort is stable, so
 * of the labels sharing a name, the one set last ends its run: keep that
 * one, unless its value is empty, then the name is dropped.  Done in place,
 * the labels only move towards the front. */
static void
_dedup(FilterXObjectMetricsLabels *self)
{
  if (self->deduped)
    return;
  g_assert(!filterx_object_is_preserved(&self->super.super));

  StatsClusterLabel *labels = _storage(self)->labels;
  guint len = self->len;

  stats_cluster_labels_sort(labels, len);

  guint kept = 0;
  for (guint i = 0; i < len; i++)
    {
      if (i + 1 < len && stats_cluster_label_name_equals(&labels[i], labels[i + 1].name, labels[i + 1].name_len))
        continue;
      if (labels[i].value_len)
        labels[kept++] = labels[i];
    }
  self->len = kept;
  self->deduped = TRUE;
}

static gboolean
_normalize_key(FilterXObject *key, const gchar **key_str, gsize *key_len)
{
  const gchar *error;
  if (!filterx_mapping_normalize_key_as_string(key, key_str, key_len, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }
  return TRUE;
}

/* the label named @key_str, NULL if there is none */
static StatsClusterLabel *
_find_label(FilterXObjectMetricsLabels *self, const gchar *key_str, gsize key_len)
{
  _dedup(self);

  StatsClusterLabel name = stats_cluster_label_len(key_str, key_len, NULL, 0);
  gsize lo = 0, hi = self->len;
  while (lo < hi)
    {
      gsize mid = lo + (hi - lo) / 2;
      gint cmp = stats_cluster_label_name_cmp(&_storage(self)->labels[mid], &name);
      if (cmp == 0)
        return &_storage(self)->labels[mid];
      if (cmp < 0)
        lo = mid + 1;
      else
        hi = mid;
    }

  return NULL;
}

static void
_remove_label(FilterXObjectMetricsLabels *self, StatsClusterLabel *label)
{
  StatsClusterLabel *end = &_storage(self)->labels[self->len];
  memmove(label, label + 1, (end - label - 1) * sizeof(StatsClusterLabel));
  self->len--;
  self->packed = FALSE;
}

static gboolean
_marshal(FilterXObject *s, GString *repr, LogMessageValueType *t)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _dedup(self);
  stats_prometheus_format_labels_append(_storage(self)->labels, self->len, repr);
  if (t)
    *t = LM_VT_STRING;
  return TRUE;
}

static void
_format(FilterXObjectMetricsLabels *self, GString *buf)
{
  g_string_append(buf, "metrics_labels('");
  stats_prometheus_format_labels_append(_storage(self)->labels, self->len, buf);
  g_string_append(buf, "')");
}

static gboolean
_str(FilterXObject *s, GString *str)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _dedup(self);
  _format(self, str);
  return TRUE;
}

/* the labels as they were set, unless something read them since */
static gboolean
_repr(FilterXObject *s, GString *repr)
{
  _format((FilterXObjectMetricsLabels *) s, repr);
  return TRUE;
}

static gboolean
_len(FilterXObject *s, guint64 *len)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _dedup(self);
  *len = self->len;
  return TRUE;
}

static FilterXObject *
_get_subscript(FilterXObject *s, FilterXObject *key)
{
  const gchar *key_str;
  gsize key_len;
  if (!_normalize_key(key, &key_str, &key_len))
    return NULL;

  StatsClusterLabel *label = _find_label((FilterXObjectMetricsLabels *) s, key_str, key_len);
  if (!label)
    return NULL;
  return filterx_string_new(label->value, label->value_len);
}

/* a new string object with @obj formatted, for a value that is not a string */
static FilterXObject *
_obj_to_string(FilterXObject *obj, const gchar **str, gsize *len)
{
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

/* Claims an unclaimed reference of a label to @str: the same object may
 * back several labels, or a label that was removed, so each label name and
 * value keeps one slot of objects[] alive */
static gboolean
_claim_object(FilterXObjectMetricsLabels *self, const gchar *str, guint64 *names_claimed, guint64 *values_claimed)
{
  for (guint i = 0; i < self->len; i++)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];
      guint64 bit = G_GUINT64_CONSTANT(1) << i;

      if (!(*names_claimed & bit) && label->name == str)
        {
          *names_claimed |= bit;
          return TRUE;
        }
      if (!(*values_claimed & bit) && label->value_len && label->value == str)
        {
          *values_claimed |= bit;
          return TRUE;
        }
    }
  return FALSE;
}

/* objects[] holds two slots per label, so it only runs out after labels
 * were removed, whose objects are still kept: release those */
static void
_release_unused_objects(FilterXObjectMetricsLabels *self)
{
  G_STATIC_ASSERT(FILTERX_METRICS_LABELS_MAX <= 64);
  guint64 names_claimed = 0, values_claimed = 0;

  guint kept = 0;
  for (guint i = 0; i < self->objects_len; i++)
    {
      FilterXObject *object = _storage(self)->objects[i];
      const gchar *str;
      gsize len;
      if (!filterx_object_extract_string_ref(object, &str, &len))
        g_assert_not_reached();

      if (_claim_object(self, str, &names_claimed, &values_claimed))
        _storage(self)->objects[kept++] = object;
      else
        filterx_object_unref(object);
    }
  self->objects_len = kept;
}

/* keeps @key and @value alive as long as a label borrows @key_str/@value_str
 * from them, @key_str/@key_len point into the stored key on exit */
static void
_store_label_objects(FilterXObjectMetricsLabels *self, FilterXObject *key, const gchar **key_str, gsize *key_len,
                     FilterXObject *value)
{
  if (self->objects_len + 2 > G_N_ELEMENTS(_storage(self)->objects))
    _release_unused_objects(self);

  /* the label borrows key_str/value_str from the objects kept in
   * objects[] of the storage, so those are children of ours, the same rules
   * apply as for any container (see filterx_object_assert_child_storable()
   * and filterx_object_ref_as_child()) */
  FilterXObject *stored_key = _ref_string_as_child(key, key_str, key_len);
  filterx_object_assert_child_storable(&self->super.super, stored_key);
  _storage(self)->objects[self->objects_len++] = stored_key;

  if (value)
    {
      filterx_object_assert_child_storable(&self->super.super, value);
      _storage(self)->objects[self->objects_len++] = value;
    }
}

/* All labels are taken and deduped: a name that is set again replaces its
 * label in place, which keeps them sorted and deduped */
static gboolean
_replace_label(FilterXObjectMetricsLabels *self, FilterXObject *key, const gchar *key_str, gsize key_len,
               FilterXObject *value, const gchar *value_str, gsize value_len)
{
  StatsClusterLabel *label = _find_label(self, key_str, key_len);
  if (!label)
    {
      filterx_eval_push_error_info_printf("Failed to set metrics label",
                                          "Too many labels, at most %d are supported",
                                          FILTERX_METRICS_LABELS_MAX);
      filterx_object_unref(value);
      return FALSE;
    }

  self->packed = FALSE;
  if (!value)
    {
      _remove_label(self, label);
      return TRUE;
    }

  /* every slot of objects[] may be claimed by the labels, let the old name
   * and value of this one go, see _release_unused_objects() */
  *label = stats_cluster_label_len(NULL, 0, NULL, 0);
  _store_label_objects(self, key, &key_str, &key_len, value);
  *label = stats_cluster_label_len(key_str, key_len, value_str, value_len);
  return TRUE;
}

/* Appends a label, null and empty values as a label without a value, see
 * FilterXObjectMetricsLabels.  The caller marks and reclaims the scratch
 * buffers. */
static gboolean
_set_label(FilterXObjectMetricsLabels *self, FilterXObject *key, FilterXObject *new_value)
{
  const gchar *key_str;
  gsize key_len;
  if (!_normalize_key(key, &key_str, &key_len))
    return FALSE;

  const gchar *value_str = NULL;
  gsize value_len = 0;
  FilterXObject *value = NULL;
  if (filterx_object_extract_string_ref(new_value, &value_str, &value_len))
    {
      if (value_len)
        value = _ref_string_as_child(new_value, &value_str, &value_len);
    }
  else if (!filterx_object_is_type(new_value, &FILTERX_TYPE_NAME(null)))
    {
      value = _obj_to_string(new_value, &value_str, &value_len);
      if (!value)
        return FALSE;
      if (!value_len)
        {
          filterx_object_unref(value);
          value = NULL;
        }
    }
  if (!value)
    value_str = NULL;

  /* duplicates and empty values take a slot until they are deduped */
  if (self->len >= FILTERX_METRICS_LABELS_MAX)
    {
      _dedup(self);
      if (self->len >= FILTERX_METRICS_LABELS_MAX)
        return _replace_label(self, key, key_str, key_len, value, value_str, value_len);
    }

  _store_label_objects(self, key, &key_str, &key_len, value);
  _storage(self)->labels[self->len++] = stats_cluster_label_len(key_str, key_len, value_str, value_len);
  self->deduped = FALSE;
  self->packed = FALSE;
  return TRUE;
}

static gboolean
_set_subscript(FilterXObject *s, FilterXObject *key, FilterXObject **new_value)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  ScratchBuffersMarker marker;
  scratch_buffers_mark(&marker);

  gboolean success = _set_label(self, key, *new_value);

  scratch_buffers_reclaim_marked(marker);
  return success;
}

static gboolean
_merge_elem(FilterXObject *key, FilterXObject *value, gpointer user_data)
{
  return _set_label((FilterXObjectMetricsLabels *) user_data, key, value);
}

/* labels += mapping: appends the elements of the mapping as labels, the
 * same as setting them one by one, but without the generic merge going
 * through set_subscript() of the container for each of them */
static FilterXObject *
_add_inplace(FilterXObject *s, FilterXObject *container, FilterXObject *other)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;
  FilterXObject *typed_other = filterx_ref_unwrap_ro(other);

  /* labels += labels: every label has this value already */
  if (typed_other == s)
    return filterx_object_ref(container ? container : s);

  if (!filterx_object_is_type(typed_other, &FILTERX_TYPE_NAME(mapping)))
    return FILTERX_TYPE_NAME(mapping).add_inplace(s, container, other);

  ScratchBuffersMarker marker;
  scratch_buffers_mark(&marker);

  gboolean success = filterx_object_iter(typed_other, _merge_elem, self);

  scratch_buffers_reclaim_marked(marker);
  if (!success)
    return NULL;
  return filterx_object_ref(container ? container : s);
}

static gboolean
_is_key_set(FilterXObject *s, FilterXObject *key)
{
  const gchar *key_str;
  gsize key_len;
  if (!_normalize_key(key, &key_str, &key_len))
    return FALSE;

  return _find_label((FilterXObjectMetricsLabels *) s, key_str, key_len) != NULL;
}

static gboolean
_unset_key(FilterXObject *s, FilterXObject *key)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  const gchar *key_str;
  gsize key_len;
  if (!_normalize_key(key, &key_str, &key_len))
    return FALSE;

  StatsClusterLabel *label = _find_label(self, key_str, key_len);
  if (label)
    _remove_label(self, label);

  return TRUE;
}

static gboolean
_iter(FilterXObject *s, FilterXObjectIterFunc func, gpointer user_data)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _dedup(self);

  /* func() may append to this very object, as in "labels += labels" */
  guint len = self->len;
  for (guint i = 0; i < len; i++)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];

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
 * objects[] of the storage, so sharing those (as a shallow copy would) would leave the
 * clone depending on the original's storage: the allocator, the message,
 * whatever the originals happened to borrow from.  Re-create every name and
 * value as a string of the clone's own instead -- filterx_ref_dup() is
 * expected to hand back an independent object, that is what the retain
 * machinery builds on. */
static FilterXObject *
_deep_clone(FilterXObjectMetricsLabels *self)
{
  FilterXObjectMetricsLabels *cloned = (FilterXObjectMetricsLabels *) filterx_object_metrics_labels_new();

  for (guint i = 0; i < self->len; i++)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];
      StatsClusterLabel *cloned_label = &_storage(cloned)->labels[i];

      FilterXObject *name = filterx_string_new(label->name, label->name_len);
      gsize name_len;
      const gchar *name_str = filterx_string_get_value_ref(name, &name_len);
      _storage(cloned)->objects[cloned->objects_len++] = name;

      const gchar *value_str = NULL;
      gsize value_len = 0;
      if (label->value_len)
        {
          FilterXObject *value = filterx_string_new(label->value, label->value_len);
          value_str = filterx_string_get_value_ref(value, &value_len);
          _storage(cloned)->objects[cloned->objects_len++] = value;
        }

      *cloned_label = stats_cluster_label_len(name_str, name_len, value_str, value_len);
    }
  cloned->len = self->len;

  return &cloned->super.super;
}

/* The copy copy-on-write makes, like a dict's: the names and values are
 * immutable strings, the clone takes a reference to them and keeps
 * borrowing the same bytes.  The sort, dedup and blob are copied along. */
static FilterXObject *
_shallow_clone(FilterXObjectMetricsLabels *self)
{
  FilterXObjectMetricsLabels *cloned = (FilterXObjectMetricsLabels *) filterx_object_metrics_labels_new();

  memcpy(_storage(cloned)->labels, _storage(self)->labels, self->len * sizeof(StatsClusterLabel));
  cloned->len = self->len;
  for (guint i = 0; i < self->objects_len; i++)
    {
      FilterXObject *child = _storage(self)->objects[i];
      FilterXObject *copy = filterx_object_copy(child);
#if SYSLOG_NG_ENABLE_DEBUG
      g_assert(("the labels borrow the children's bytes, a copy must be the same object" && copy == child));
#endif
      _storage(cloned)->objects[i] = copy;
    }

  cloned->objects_len = self->objects_len;
  cloned->deduped = self->deduped;
  cloned->packed = self->packed;
  if (self->blob)
    {
      cloned->blob = g_string_new_len(self->blob->str, self->blob->len);
      cloned->blob_hash = self->blob_hash;
    }

  return &cloned->super.super;
}

static FilterXObject *
_clone_container(FilterXObject *s, FilterXObject *container, FilterXObject *child_of_interest, gboolean dup)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  if (dup)
    return _deep_clone(self);
  return _shallow_clone(self);
}

static FilterXObject *
_clone(FilterXObject *s)
{
  return _clone_container(s, NULL, NULL, FALSE);
}

static void
_free(FilterXObject *s)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  for (guint i = 0; i < self->objects_len; i++)
    filterx_object_unref(_storage(self)->objects[i]);
  if (self->blob)
    g_string_free(self->blob, TRUE);
  filterx_object_free_method(s);
}

/* packs the deduped labels into blob, a frozen object is packed when it is
 * frozen, the same as it is deduped, see _dedup() */
static void
_pack(FilterXObjectMetricsLabels *self)
{
  _dedup(self);
  if (self->packed)
    return;
  g_assert(!filterx_object_is_preserved(&self->super.super));

  if (!self->blob)
    self->blob = g_string_sized_new(256);
  g_string_truncate(self->blob, 0);
  stats_cluster_labels_pack(_storage(self)->labels, self->len, self->blob);
  self->blob_hash = stats_cluster_labels_blob_hash(self->blob->str, self->blob->len);
  self->packed = TRUE;
}

static void
_freeze(FilterXObject *s, FilterXObjectFreezer *freezer)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _pack(self);
  _release_unused_objects(self);

  filterx_object_freezer_keep(freezer, s);
  for (guint i = 0; i < self->objects_len; i++)
    filterx_object_freeze(_storage(self)->objects[i], freezer);
}

/* the labels as a metric uses them */
StatsClusterLabel *
filterx_object_metrics_labels_get_value_ref(FilterXObject *s, gsize *len)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _dedup(self);

  *len = self->len;
  return _storage(self)->labels;
}

/* the labels of filterx_object_metrics_labels_get_value_ref() as a single
 * block, valid until the object changes */
void
filterx_object_metrics_labels_get_blob(FilterXObject *s, StatsClusterLabelsBlob *blob)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _pack(self);
  blob->data = self->blob->str;
  blob->len = self->blob->len;
  blob->hash = self->blob_hash;
}

FilterXObject *
filterx_object_metrics_labels_new(void)
{
  /* the storage follows the object, and the two still fit the allocator */
  G_STATIC_ASSERT(sizeof(FilterXObjectMetricsLabels) + sizeof(FilterXMetricsLabelsStorage)
                  <= FILTERX_ALLOCATOR_MAX_ALLOC_SIZE);
  FilterXObjectMetricsLabels *self = filterx_new_object_with_extra(FilterXObjectMetricsLabels,
                                     sizeof(FilterXMetricsLabelsStorage));
  filterx_mapping_init_instance(&self->super, &FILTERX_TYPE_NAME(metrics_labels));

  return &self->super.super;
}

FilterXObject *
filterx_simple_function_metrics_labels(FilterXExpr *s, FilterXObject *args[], gsize args_len)
{
  if (!args || !args_len)
    return filterx_object_metrics_labels_new();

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

  FilterXObject *metrics_labels = filterx_object_metrics_labels_new();

  FilterXObject *merged = _add_inplace(metrics_labels, NULL, typed_obj);
  if (!merged)
    {
      filterx_object_unref(metrics_labels);
      filterx_simple_function_argument_error(s, "failed to cast dict into metrics_labels. "
                                             METRICS_LABELS_USAGE);
      return NULL;
    }
  filterx_object_unref(merged);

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

  /* the same as any read does, it does not change what the labels mean */
  _dedup((FilterXObjectMetricsLabels *) filterx_ref_unwrap_ro(obj));
  return filterx_boolean_new(TRUE);
}

/* changes its argument in place, so it is not a simple function, those only read their arguments */
FilterXExpr *
filterx_function_dedup_metrics_labels_new(FilterXFunctionArgs *args, GError **error)
{
  FilterXExpr *self = filterx_simple_function_new("dedup_metrics_labels", args,
                                                  filterx_simple_function_dedup_metrics_labels, error);

  if (self)
    self->effects |= FXE_WRITE;
  return self;
}

FILTERX_DEFINE_TYPE(metrics_labels, FILTERX_TYPE_NAME(mapping),
                    .is_mutable = TRUE,
                    .truthy = _truthy,
                    .marshal = _marshal,
                    .str = _str,
                    .repr = _repr,
                    .clone = _clone,
                    .clone_container = _clone_container,
                    .get_subscript = _get_subscript,
                    .set_subscript = _set_subscript,
                    .add_inplace = _add_inplace,
                    .is_key_set = _is_key_set,
                    .unset_key = _unset_key,
                    .iter = _iter,
                    .len = _len,
                    .freeze = _freeze,
                    .free_fn = _free,
                   );
