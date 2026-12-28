/*
 * Copyright (c) 2024 Attila Szakacs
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

#include "filterx/expr-literal-container.h"
#include "filterx/expr-literal.h"
#include "filterx/object-primitive.h"
#include "filterx/object-dict.h"
#include "filterx/object-list.h"
#include "filterx/object-tuple.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-object.h"
#include "filterx/object-null.h"
#include "filterx/object-message-value.h"
#include "filterx/object-extractor.h"
#include "filterx/filterx-plist.h"
#include "filterx/filterx-sequence.h"

/* Object Members (e.g. key-value) */

struct FilterXLiteralElement_
{
  FilterXExpr *key;
  FilterXExpr *value;
  gint64 anchor;
  guint8 nullv:1;
};

static void
_literal_element_set_anchor(FilterXLiteralElement *self, gint64 anchor)
{
  self->anchor = anchor;
}

static void
_literal_element_unset_anchor(FilterXLiteralElement *self)
{
  self->anchor = -1;
}

static gboolean
_literal_element_is_literal(FilterXLiteralElement *self)
{
  return (!self->key || filterx_expr_is_literal(self->key)) && filterx_expr_is_literal(self->value);
}

void
filterx_literal_element_free(FilterXLiteralElement *self)
{
  filterx_expr_unref(self->key);
  filterx_expr_unref(self->value);
  g_free(self);
}

FilterXLiteralElement *
filterx_literal_element_new(FilterXExpr *key, FilterXExpr *value)
{
  FilterXLiteralElement *self = g_new0(FilterXLiteralElement, 1);

  self->key = key;
  self->value = value;
  self->anchor = -1;
  return self;
}

FilterXLiteralElement *
filterx_nullv_literal_element_new(FilterXExpr *key, FilterXExpr *value)
{
  FilterXLiteralElement *self = filterx_literal_element_new(key, value);

  self->nullv = TRUE;

  return self;
}


/* Literal Object */

struct FilterXLiteralContainer_
{
  FilterXExpr super;
  FilterXObject *(*eval_early)(FilterXLiteralContainer *self);
  FilterXPointerList elements;
  FilterXPointerList nonliteral_elements;

  /* half initialized container, non-literal fields are set to nulls so we
   * can populate them at runtime */
  FilterXObject *sparse_container;
};

gsize
filterx_literal_container_len(FilterXExpr *s)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;
  return filterx_pointer_list_get_length(&self->elements);
}

static inline FilterXObject *
_literal_container_eval_expr(FilterXExpr *expr, gboolean early_eval, gboolean support_sparse_container)
{
  if (early_eval)
    {
      if (filterx_expr_is_literal(expr))
        return filterx_literal_get_value(expr);
      if (support_sparse_container)
        return filterx_null_new();
      else
        return NULL;
    }
  else
    return filterx_expr_eval(expr);
}

static void
_literal_container_unset_anchors(FilterXLiteralContainer *self)
{
  gsize len = filterx_pointer_list_get_length(&self->elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);
      _literal_element_unset_anchor(elem);
    }
}

static FilterXExpr *
_literal_container_optimize(FilterXExpr *s)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  gboolean literal = TRUE;
  gsize len = filterx_pointer_list_get_length(&self->elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);

      if (!_literal_element_is_literal(elem))
        {
          literal = FALSE;
          filterx_pointer_list_add(&self->nonliteral_elements, elem);
        }
    }
  FilterXObject *container = self->eval_early(self);
  if (!container)
    {
      filterx_eval_clear_errors();
      return NULL;
    }
  if (literal)
    {
      /* self may have other references that still evaluate it, without a sparse_container */
      _literal_container_unset_anchors(self);
      return filterx_literal_new(container);
    }
  else
    {
      self->sparse_container = container;
      filterx_eval_freeze_object(&self->sparse_container);
    }

  return NULL;
}

static gboolean
_literal_container_init(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  filterx_pointer_list_seal(&self->elements);
  filterx_pointer_list_seal(&self->nonliteral_elements);
  return filterx_expr_init_method(s, cfg);
}

void
_literal_container_free(FilterXExpr *s)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  filterx_object_unref(self->sparse_container);
  filterx_pointer_list_clear(&self->elements, (GDestroyNotify) filterx_literal_element_free);
  filterx_pointer_list_clear(&self->nonliteral_elements, NULL);
  filterx_expr_free_method(s);
}

static gboolean
_literal_container_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  gsize len = filterx_pointer_list_get_length(&self->elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);

      if (elem->key)
        {
          if (!filterx_expr_visit(s, &elem->key, f, user_data))
            return FALSE;
        }

      if (!filterx_expr_visit(s, &elem->value, f, user_data))
        return FALSE;
    }

  return TRUE;
}

FilterXObject *
filterx_literal_container_get_sparse_container(FilterXExpr *s)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;
  return self->sparse_container;
}

gboolean
filterx_literal_container_infer_nonliteral_elements(FilterXExpr *s, FilterXTypeEnv *env, const FilterXAccessPath *base)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  if (!self->sparse_container)
    return TRUE;

  gboolean all_keys_recorded = TRUE;
  gsize len = filterx_pointer_list_get_length(&self->nonliteral_elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->nonliteral_elements, i);

      /* _literal_dict_store_elem() leaves the slot unset when a nullv value is null, so the key
       * may or may not exist at runtime and recording either fact would be a lie */
      if (elem->nullv)
        {
          all_keys_recorded = FALSE;
          continue;
        }

      FilterXAccessPath child = *base;
      if (!filterx_access_path_append_step(&child, filterx_literal_key_expr_to_path_step(elem->key)))
        {
          all_keys_recorded = FALSE;
          continue;
        }

      filterx_type_env_set_shape_at_path(env, &child, elem->value);
    }

  return all_keys_recorded;
}

#if SYSLOG_NG_ENABLE_JIT
static void
_literal_dict_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  filterx_expr_infer_types_default(s, env);
  s->static_type = FILTERX_STATIC_TYPE_DICT;
}

static void
_literal_list_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  filterx_expr_infer_types_default(s, env);
  s->static_type = FILTERX_STATIC_TYPE_LIST;
}

#endif

/* implements destructuring assignment, e.g. "(a, b) = expr;" or
 * "[a, b] = expr;" */
static gboolean
_literal_container_assign(FilterXExpr *s, FilterXObject **new_value)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  if (filterx_object_is_type(*new_value, &FILTERX_TYPE_NAME(message_value)))
    {
      FilterXObject *unmarshalled = filterx_object_unmarshal(*new_value);
      filterx_object_unref(*new_value);
      *new_value = unmarshalled;
    }
  FilterXObject *rhs = *new_value;
  if (!filterx_object_is_type_or_ref(rhs, &FILTERX_TYPE_NAME(sequence)))
    {
      filterx_eval_push_error("Unpacking assignment requires a sequence (tuple or list) on the right hand side", rhs);
      return FALSE;
    }

  guint64 rhs_len;
  if (!filterx_object_len(rhs, &rhs_len))
    {
      filterx_eval_push_error("Failed to determine the length of the value to unpack", rhs);
      return FALSE;
    }

  gsize lhs_len = filterx_pointer_list_get_length(&self->elements);
  if ((guint64) lhs_len != rhs_len)
    {
      filterx_eval_push_error_info_printf("Unpacking assignment element count mismatch",
                                          "expected %" G_GSIZE_FORMAT " values, got %" G_GUINT64_FORMAT,
                                          lhs_len, rhs_len);
      return FALSE;
    }

  for (gsize i = 0; i < lhs_len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index_fast(&self->elements, i);

      FilterXObject *slot_value = filterx_sequence_get_subscript(rhs, i);
      if (!slot_value)
        {
          filterx_eval_push_error_info_printf("Unpacking assignment failed",
                                              "failed to retrieve element %" G_GSIZE_FORMAT, i);
          return FALSE;
        }

      gboolean ok = filterx_expr_assign(elem->value, &slot_value);
      filterx_object_unref(slot_value);
      if (!ok)
        {
          filterx_eval_push_error_info_printf("Unpacking assignment failed",
                                              "cannot assign to unpacking target %" G_GSIZE_FORMAT, i);
          return FALSE;
        }
    }

  return TRUE;
}

static void
_literal_container_init_instance(FilterXLiteralContainer *self, const gchar *type)
{
  filterx_expr_init_instance(&self->super, type, FXE_READ);
  self->super.optimize = _literal_container_optimize;
  self->super.init = _literal_container_init;
  self->super.walk_children = _literal_container_walk;
  self->super.free_fn = _literal_container_free;
  filterx_pointer_list_init(&self->elements);
  filterx_pointer_list_init(&self->nonliteral_elements);
}

/* Literal dict objects */

static inline gboolean
_literal_dict_eval_elem(FilterXLiteralContainer *self, FilterXLiteralElement *elem, FilterXObject **pkey,
                        FilterXObject **pvalue, gboolean early_eval)
{
  FilterXObject *key = NULL;
  FilterXObject *value = NULL;
  gboolean success = FALSE;

  key = _literal_container_eval_expr(elem->key, early_eval, TRUE);
  if (!key)
    {
      goto exit;
    }

  value = _literal_container_eval_expr(elem->value, early_eval, TRUE);
  if (!value && !elem->nullv)
    {
      goto exit;
    }

  success = TRUE;
exit:
  if (success)
    {
      *pkey = key;
      *pvalue = value;
    }
  else
    {
      filterx_object_unref(key);
      filterx_object_unref(value);
    }
  return success;
}

static inline gboolean
_literal_dict_store_elem(FilterXLiteralContainer *self, FilterXObject *dict_ref, FilterXObject *dict,
                         FilterXLiteralElement *elem, FilterXObject *key, FilterXObject *value, gboolean early_eval)
{
  gboolean success = FALSE;
  if (elem->nullv)
    {
      if (!value)
        {
          filterx_eval_dump_errors("FilterX: null coalesce assignment suppressing error");
        }
      else if (filterx_object_extract_null(value))
        {
          filterx_object_unref(value);
          value = NULL;
        }
      success = TRUE;
    }

  if (value)
    {
      value = filterx_object_cow_fork2(value, NULL);
      if (!early_eval && elem->anchor >= 0)
        {
          /* runtime with an anchor already present, the parent link goes
           * after the store: cow_store() grounds the xref, which clears
           * parent_container */
          filterx_dict_set_subscript_by_anchor(dict, elem->anchor, &value);
          filterx_ref_set_parent_container(value, dict_ref);
          success = TRUE;
        }
      else if (early_eval && filterx_object_is_key_set(dict_ref, key))
        {
          /* overlapping keys, bail out with failure and evaluate dict at runtime */
          success = FALSE;
        }
      else
        {
          /* early_eval or no anchor (e.g. no optimize) */
          success = filterx_object_set_subscript(dict_ref, key, &value);

          if (early_eval && success)
            {
              _literal_element_set_anchor(elem, filterx_dict_get_anchor_for_key(dict, key));
            }
        }

      if (!success)
        filterx_eval_push_error_static_info("Failed to create literal container",
                                            "Failed to set value in container");
      filterx_object_unref(value);

    }
  filterx_object_unref(key);
  return success;
}

static FilterXObject *
_literal_dict_eval_early(FilterXLiteralContainer *self)
{
  gsize len = filterx_pointer_list_get_length(&self->elements);
  FilterXObject *dict_ref = filterx_dict_sized_new(len);

  FilterXObject *dict = filterx_ref_unwrap_rw(dict_ref);

  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);

      FilterXObject *key, *value;
      if (!_literal_dict_eval_elem(self, elem, &key, &value, TRUE))
        goto error;

      if (!_literal_dict_store_elem(self, dict_ref, dict, elem, key, value, TRUE))
        goto error;
    }

  return dict_ref;
error:
  _literal_container_unset_anchors(self);
  filterx_object_unref(dict_ref);
  return NULL;
}

static FilterXObject *
_literal_dict_eval(FilterXExpr *s)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;
  FilterXPointerList *pl = &self->elements;

  FilterXObject *dict_ref;
  if (self->sparse_container)
    {
      dict_ref = filterx_object_cow_fork(&self->sparse_container);
      pl = &self->nonliteral_elements;
    }
  else
    dict_ref = filterx_dict_new();
  FilterXObject *dict = filterx_ref_unwrap_rw(dict_ref);

  gsize len = filterx_pointer_list_get_length(pl);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index_fast(pl, i);

      FilterXObject *key, *value;
      if (!_literal_dict_eval_elem(self, elem, &key, &value, FALSE))
        goto error;

      if (!_literal_dict_store_elem(self, dict_ref, dict, elem, key, value, FALSE))
        goto error;
    }

  return dict_ref;
error:
  filterx_object_unref(dict_ref);
  return NULL;
}

/* Evaluates the elements of a literal dict into @keys and @values, for a
 * caller that stores them somewhere else than a dict of their own (e.g.
 * "mapping += {...}").  An element whose value is null or fails with ?? is
 * skipped, as when the dict is built.  The caller makes sure that the dict
 * has at most @max elements.  Returns the number of elements evaluated, or
 * -1 on error (nothing is returned then). */
gssize
filterx_literal_dict_eval_elements(FilterXExpr *s, FilterXObject **keys, FilterXObject **values, gsize max)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  gsize len = filterx_pointer_list_get_length(&self->elements);
  g_assert(len <= max);

  gsize n = 0;
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index_fast(&self->elements, i);

      FilterXObject *key, *value;
      if (!_literal_dict_eval_elem(self, elem, &key, &value, FALSE))
        goto error;

      if (elem->nullv)
        {
          if (!value)
            filterx_eval_dump_errors("FilterX: null coalesce assignment suppressing error");
          if (!value || filterx_object_extract_null(value))
            {
              filterx_object_unref(value);
              filterx_object_unref(key);
              continue;
            }
        }

      keys[n] = key;
      values[n] = value;
      n++;
    }

  return n;
error:
  for (gsize i = 0; i < n; i++)
    {
      filterx_object_unref(keys[i]);
      filterx_object_unref(values[i]);
    }
  return -1;
}

/* Literal dict objects */

gboolean
filterx_literal_dict_foreach(FilterXExpr *s, FilterXLiteralDictForeachFunc func, gpointer user_data)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  gsize len = filterx_pointer_list_get_length(&self->elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);

      if (!func(elem->key, elem->value, user_data))
        return FALSE;
    }

  return TRUE;
}

FilterXExpr *
filterx_literal_dict_new(GList *elements)
{
  FilterXLiteralContainer *self = g_new0(FilterXLiteralContainer, 1);

  _literal_container_init_instance(self, FILTERX_EXPR_TYPE_NAME(literal_dict));
  self->super.eval = _literal_dict_eval;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _literal_dict_infer_types;
#endif
  self->eval_early = _literal_dict_eval_early;
  filterx_pointer_list_add_list(&self->elements, elements);

  return &self->super;
}

/* Literal list objects */

static inline gboolean
_literal_list_eval_elem(FilterXLiteralContainer *self, FilterXLiteralElement *elem, FilterXObject *result,
                        gboolean early_eval)
{
  FilterXObject *key = NULL;
  FilterXObject *value = NULL;
  gboolean success = FALSE;

  value = _literal_container_eval_expr(elem->value, early_eval, FALSE);
  if (!value)
    {
      goto exit;
    }

  value = filterx_object_cow_fork2(value, NULL);
  success = filterx_object_set_subscript(result, key, &value);

  if (!success)
    {
      filterx_eval_push_error_static_info("Failed to create literal container",
                                          "Failed to set value in container");
      goto exit;
    }
exit:
  filterx_object_unref(key);
  filterx_object_unref(value);
  return success;
}

/*
 * This is an inline version with two variants,
 *
 * "fastpath" == TRUE means we * are doing this at eval time by which point
 *                    we already did a filterx_plist_seal()
 *
 * "fastpath" == FALSE means we are still doing this at compilation time and
 *               seal is yet to be called.
 */
static inline FilterXObject *
_literal_list_eval_adaptive(FilterXExpr *s, gboolean early_eval)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  FilterXObject *result = filterx_list_new();

  gsize len = filterx_pointer_list_get_length(&self->elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem;

      if (early_eval)
        elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);
      else
        elem = (FilterXLiteralElement *) filterx_pointer_list_index_fast(&self->elements, i);

      if (!_literal_list_eval_elem(self, elem, result, early_eval))
        goto error;
    }

  return result;
error:
  filterx_object_unref(result);
  return NULL;
}

/* evaluate during optimize while the expressions are yet to be initialized */
static FilterXObject *
_literal_list_eval_early(FilterXLiteralContainer *self)
{
  return _literal_list_eval_adaptive(&self->super, TRUE);
}

static FilterXObject *
_literal_list_eval(FilterXExpr *s)
{
  return _literal_list_eval_adaptive(s, FALSE);
}

gboolean
filterx_literal_list_foreach(FilterXExpr *s, FilterXLiteralListForeachFunc func, gpointer user_data)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  gsize len = filterx_pointer_list_get_length(&self->elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);

      if (!func(i, elem->value, user_data))
        return FALSE;
    }

  return TRUE;
}

FilterXExpr *
filterx_literal_list_new(GList *elements)
{
  FilterXLiteralContainer *self = g_new0(FilterXLiteralContainer, 1);

  _literal_container_init_instance(self, FILTERX_EXPR_TYPE_NAME(literal_list));
  self->super.eval = _literal_list_eval;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _literal_list_infer_types;
#endif
  self->super.assign = _literal_container_assign;
  self->eval_early = _literal_list_eval_early;
  filterx_pointer_list_add_list(&self->elements, elements);

  return &self->super;
}

/* Literal tuple objects */

static inline gboolean
_literal_tuple_eval_elem(FilterXLiteralContainer *self, FilterXLiteralElement *elem, FilterXObject *result,
                         gboolean early_eval)
{
  FilterXObject *value = NULL;

  value = _literal_container_eval_expr(elem->value, early_eval, FALSE);
  if (!value)
    return FALSE;

  value = filterx_object_cow_fork2(value, NULL);
  filterx_tuple_set_subscript(result, filterx_tuple_get_length(result), value);
  filterx_object_unref(value);
  return TRUE;
}

/*
 * This is an inline version with two variants,
 *
 * "fastpath" == TRUE means we * are doing this at eval time by which point
 *                    we already did a filterx_ptuple_seal()
 *
 * "fastpath" == FALSE means we are still doing this at compilation time and
 *               seal is yet to be called.
 */
static inline FilterXObject *
_literal_tuple_eval_adaptive(FilterXExpr *s, gboolean early_eval)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  gsize len = filterx_pointer_list_get_length(&self->elements);
  FilterXObject *result = filterx_tuple_new(len);

  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem;

      if (early_eval)
        elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);
      else
        elem = (FilterXLiteralElement *) filterx_pointer_list_index_fast(&self->elements, i);

      if (!_literal_tuple_eval_elem(self, elem, result, early_eval))
        goto error;
    }

  return result;
error:
  filterx_object_unref(result);
  return NULL;
}

/* evaluate during optimize while the expressions are yet to be initialized */
static FilterXObject *
_literal_tuple_eval_early(FilterXLiteralContainer *self)
{
  return _literal_tuple_eval_adaptive(&self->super, TRUE);
}

static FilterXObject *
_literal_tuple_eval(FilterXExpr *s)
{
  return _literal_tuple_eval_adaptive(s, FALSE);
}

gboolean
filterx_literal_tuple_foreach(FilterXExpr *s, FilterXLiteralListForeachFunc func, gpointer user_data)
{
  FilterXLiteralContainer *self = (FilterXLiteralContainer *) s;

  gsize len = filterx_pointer_list_get_length(&self->elements);
  for (gsize i = 0; i < len; i++)
    {
      FilterXLiteralElement *elem = (FilterXLiteralElement *) filterx_pointer_list_index(&self->elements, i);

      if (!func(i, elem->value, user_data))
        return FALSE;
    }

  return TRUE;
}

FilterXExpr *
filterx_literal_tuple_new(GList *elements)
{
  FilterXLiteralContainer *self = g_new0(FilterXLiteralContainer, 1);

  _literal_container_init_instance(self, FILTERX_EXPR_TYPE_NAME(literal_tuple));
  self->super.eval = _literal_tuple_eval;
  self->super.assign = _literal_container_assign;
  self->eval_early = _literal_tuple_eval_early;
  filterx_pointer_list_add_list(&self->elements, elements);

  return &self->super;
}

FILTERX_EXPR_DEFINE_TYPE(literal_list);
FILTERX_EXPR_DEFINE_TYPE(literal_dict);
FILTERX_EXPR_DEFINE_TYPE(literal_tuple);
