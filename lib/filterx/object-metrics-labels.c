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
     * set: it masks the earlier values of its name in dedup, and it is
     * dropped before the labels are used.  sorted: the labels are sorted,
     * have no empty values and blob holds them packed, with blob_hash */
    gboolean sorted;
    gboolean deduped;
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

static gboolean
_marshal(FilterXObject *s, GString *repr, LogMessageValueType *t)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  stats_prometheus_format_labels_append(_storage(self)->labels, self->len, repr);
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

  guint64 n = 0;
  for (guint i = 0; i < self->len; i++)
    n += _storage(self)->labels[i].value_len != 0;
  *len = n;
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

  for (gssize i = (gssize)(self->len) - 1; i >= 0; i--)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];
      if (stats_cluster_label_name_equals(label, key_str, key_len))
        return label->value_len ? filterx_string_new(label->value, label->value_len) : NULL;
    }

  return NULL;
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

static void _dedup(FilterXObjectMetricsLabels *self);

/* the label named @key_str, the labels are deduped */
static StatsClusterLabel *
_find_deduped_label(FilterXObjectMetricsLabels *self, const gchar *key_str, gsize key_len)
{
  for (guint i = 0; i < self->len; i++)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];
      if (stats_cluster_label_name_equals(label, key_str, key_len))
        return label;
    }
  return NULL;
}

/* All labels are taken: duplicates take a slot until they are deduped, and
 * a name that is set again replaces its label in place, which keeps the
 * labels sorted and deduped.  *@replaced is set to the label to replace,
 * NULL if there is room for one more. */
static gboolean
_make_room(FilterXObjectMetricsLabels *self, const gchar *key_str, gsize key_len, StatsClusterLabel **replaced)
{
  *replaced = NULL;
  if (self->len < FILTERX_METRICS_LABELS_MAX)
    return TRUE;

  if (!self->deduped)
    _dedup(self);
  if (self->len < FILTERX_METRICS_LABELS_MAX)
    return TRUE;

  *replaced = _find_deduped_label(self, key_str, key_len);
  if (*replaced)
    {
      /* every slot of objects[] may be claimed by the labels, let the old
       * name and value of this one go, see _release_unused_objects() */
      **replaced = stats_cluster_label_len(NULL, 0, NULL, 0);
      return TRUE;
    }

  filterx_eval_push_error_info_printf("Failed to set metrics label",
                                      "Too many labels, at most %d are supported",
                                      FILTERX_METRICS_LABELS_MAX);
  return FALSE;
}

/* Appends a label, the caller marks and reclaims the scratch buffers */
static gboolean
_append_label(FilterXObjectMetricsLabels *self, FilterXObject *key, FilterXObject *new_value)
{
  const gchar *key_str;
  gsize key_len;
  const gchar *error;
  if (!filterx_mapping_normalize_key_as_string(key, &key_str, &key_len, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  /* null and empty values are recorded as a label without a value, see
   * FilterXObjectMetricsLabels */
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

  StatsClusterLabel *replaced;
  if (!_make_room(self, key_str, key_len, &replaced))
    {
      filterx_object_unref(value);
      return FALSE;
    }

  if (self->objects_len + 2 > G_N_ELEMENTS(_storage(self)->objects))
    _release_unused_objects(self);

  /* the label borrows key_str/value_str from the objects kept in
   * objects[] of the storage, so those are children of ours, the same rules
   * apply as for any container (see filterx_object_assert_child_storable()
   * and filterx_object_ref_as_child()) */
  FilterXObject *stored_key = _ref_string_as_child(key, &key_str, &key_len);
  filterx_object_assert_child_storable(&self->super.super, stored_key);
  _storage(self)->objects[self->objects_len++] = stored_key;

  if (value)
    {
      filterx_object_assert_child_storable(&self->super.super, value);
      _storage(self)->objects[self->objects_len++] = value;
    }

  StatsClusterLabel label = stats_cluster_label_len(key_str, key_len, value_str, value_len);
  if (replaced && !value_len)
    {
      /* an empty value drops the name, the same as dedup would */
      StatsClusterLabel *end = &_storage(self)->labels[self->len];
      memmove(replaced, replaced + 1, (end - replaced - 1) * sizeof(StatsClusterLabel));
      self->len--;
    }
  else if (replaced)
    {
      *replaced = label;
    }
  else
    {
      _storage(self)->labels[self->len++] = label;
      self->deduped = FALSE;
    }
  self->sorted = FALSE;
  return TRUE;
}

static gboolean
_set_subscript(FilterXObject *s, FilterXObject *key, FilterXObject **new_value)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  ScratchBuffersMarker marker;
  scratch_buffers_mark(&marker);

  gboolean success = _append_label(self, key, *new_value);

  scratch_buffers_reclaim_marked(marker);
  return success;
}

static gboolean
_merge_elem(FilterXObject *key, FilterXObject *value, gpointer user_data)
{
  return _append_label((FilterXObjectMetricsLabels *) user_data, key, value);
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
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  const gchar *key_str;
  gsize key_len;
  const gchar *error;
  if (!filterx_mapping_normalize_key_as_string(key, &key_str, &key_len, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  for (gssize i = (gssize)(self->len) - 1; i >= 0; i--)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];
      if (stats_cluster_label_name_equals(label, key_str, key_len))
        return label->value_len != 0;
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

  for (gssize i = (gssize)(self->len) - 1; i >= 0; i--)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];
      if (stats_cluster_label_name_equals(label, key_str, key_len))
        {
          memmove(&_storage(self)->labels[i], &_storage(self)->labels[i + 1],
                  (self->len - i - 1) * sizeof(StatsClusterLabel));
          self->len--;
          self->sorted = FALSE;
        }
    }

  return TRUE;
}

static gboolean
_iter(FilterXObject *s, FilterXObjectIterFunc func, gpointer user_data)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  /* func() may append to this very object, as in "labels += labels" */
  guint len = self->len;
  for (guint i = 0; i < len; i++)
    {
      StatsClusterLabel *label = &_storage(self)->labels[i];
      if (!label->value_len)
        continue;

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
  cloned->sorted = self->sorted;
  cloned->deduped = self->deduped;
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

static void
_update_blob(FilterXObjectMetricsLabels *self)
{
  if (!self->blob)
    self->blob = g_string_sized_new(256);
  g_string_truncate(self->blob, 0);
  stats_cluster_labels_pack(_storage(self)->labels, self->len, self->blob);
  self->blob_hash = stats_cluster_labels_blob_hash(self->blob->str, self->blob->len);
}

static void
_drop_empty_values(FilterXObjectMetricsLabels *self)
{
  StatsClusterLabel *labels = _storage(self)->labels;

  guint kept = 0;
  for (guint i = 0; i < self->len; i++)
    {
      if (labels[i].value_len)
        labels[kept++] = labels[i];
    }
  self->len = kept;
}

/* sorts the labels and packs them into the blob, once for any number
 * of lookups (e.g.  update_metric() calls with the same labels).  Empty
 * values are dropped here: a dedup after this no longer sees them. */
static void
_sort(FilterXObjectMetricsLabels *self)
{
  if (self->sorted)
    return;

  stats_cluster_labels_sort(_storage(self)->labels, self->len);
  _drop_empty_values(self);
  _update_blob(self);
  self->sorted = TRUE;
}

/* The sort is stable, so of the labels sharing a name, the one set last
 * ends its run: keep that one, unless its value is empty, then the name is
 * dropped.  Done in place, the labels only move towards the front, nothing
 * is allocated. */
static void
_dedup(FilterXObjectMetricsLabels *self)
{
  StatsClusterLabel *labels = _storage(self)->labels;
  guint len = self->len;

  if (!self->sorted)
    stats_cluster_labels_sort(labels, len);

  guint kept = 0;
  for (guint i = 0; i < len; i++)
    {
      if (i + 1 < len && stats_cluster_label_name_equals(&labels[i], labels[i + 1].name, labels[i + 1].name_len))
        continue;
      if (labels[i].value_len)
        labels[kept++] = labels[i];
    }

  if (kept != len || !self->sorted)
    {
      self->len = kept;
      _update_blob(self);
    }

  self->sorted = TRUE;
  self->deduped = TRUE;
}

StatsClusterLabel *
filterx_object_metrics_labels_get_value_ref(FilterXObject *s, gsize *len)
{
  FilterXObjectMetricsLabels *self = (FilterXObjectMetricsLabels *) s;

  _sort(self);

  *len = self->len;
  return _storage(self)->labels;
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
                    .clone_container = _clone_container,
                    .get_subscript = _get_subscript,
                    .set_subscript = _set_subscript,
                    .add_inplace = _add_inplace,
                    .is_key_set = _is_key_set,
                    .unset_key = _unset_key,
                    .iter = _iter,
                    .len = _len,
                    .free_fn = _free,
                   );
