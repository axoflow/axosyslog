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

#include "filterx/func-flatten.h"
#include "filterx/filterx-mapping.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "filterx/object-extractor.h"
#include "filterx/filterx-eval.h"
#include "scratch-buffers.h"
#include "utf8utils.h"

#define FILTERX_FUNC_FLATTEN_USAGE "Usage: flatten(dict, separator=\".\")"

typedef struct FilterXFunctionFlatten_
{
  FilterXFunction super;
  FilterXExpr *dict_expr;
  gchar *separator;
  gboolean separator_safe_without_json_escaping;
} FilterXFunctionFlatten;

typedef struct FilterXFunctionFlattenKV_
{
  FilterXObject *key;
  FilterXObject *value;
} FilterXFunctionFlattenKV;

static void
_kv_init(FilterXFunctionFlattenKV *self, FilterXObject *key, FilterXObject *value)
{
  self->key = key;
  self->value = value;
}

static void
_kv_destroy(FilterXFunctionFlattenKV *self)
{
  filterx_object_unref(self->key);
  filterx_object_unref(self->value);
}

#define FILTERX_FUNC_FLATTEN_MAX_DEPTH (128)

static inline gboolean
_is_key_safe_without_json_escaping(FilterXObject *key)
{
  return filterx_object_is_type(key, &FILTERX_TYPE_NAME(string)) && !filterx_string_is_json_escaping_needed(key);
}

static gboolean
_collect_modifications_from_elem(FilterXObject *key, FilterXObject *value, gpointer user_data)
{
  FilterXFunctionFlatten *self = ((gpointer *) user_data)[0];
  GArray *flattened_kvs = ((gpointer *) user_data)[1];
  GPtrArray *top_level_dict_keys = ((gpointer *) user_data)[2];
  GString *key_buffer = ((gpointer *) user_data)[3];
  gboolean is_top_level = (gboolean) GPOINTER_TO_INT(((gpointer *) user_data)[4]);
  gboolean safe_without_json_escaping = (gboolean) GPOINTER_TO_INT(((gpointer *) user_data)[5]);
  gint depth = GPOINTER_TO_INT(((gpointer *) user_data)[6]);

  FilterXObject *dict = filterx_ref_unwrap_ro(value);
  if (filterx_object_is_type(dict, &FILTERX_TYPE_NAME(mapping)))
    {
      if (depth >= FILTERX_FUNC_FLATTEN_MAX_DEPTH)
        {
          filterx_eval_push_error("Failed to flatten object: maximum nesting depth exceeded", NULL);
          return FALSE;
        }

      if (is_top_level)
        g_ptr_array_add(top_level_dict_keys, key);

      gssize orig_len = key_buffer->len;
      const gchar *key_string;
      gsize key_length;
      if (!filterx_object_extract_string_ref(key, &key_string, &key_length))
        {
          filterx_eval_push_error("Failed to flatten object: Failed to call repr() on key", key);
          return FALSE;
        }
      if (!_is_key_safe_without_json_escaping(key))
        safe_without_json_escaping = FALSE;

      g_string_append_len(key_buffer, key_string, key_length);
      g_string_append(key_buffer, self->separator);

      gpointer inner_user_data[] =
      {
        self,
        flattened_kvs,
        NULL,
        key_buffer,
        GINT_TO_POINTER(FALSE),
        GINT_TO_POINTER(safe_without_json_escaping),
        GINT_TO_POINTER(depth + 1)
      };
      gboolean result = filterx_object_iter(dict, _collect_modifications_from_elem, inner_user_data);

      g_string_truncate(key_buffer, orig_len);
      return result;
    }

  if (is_top_level)
    {
      /* Top level leaf. This KV does not need flattening, we can keep it. */
      return TRUE;
    }

  /* Not top level leaf. This KV needs flattening. */
  gssize orig_len = key_buffer->len;
  const gchar *key_string;
  gsize key_length;
  if (!filterx_object_extract_string_ref(key, &key_string, &key_length))
    {
      filterx_eval_push_error("Failed to flatten object: Failed to call repr() on key", key);
      return FALSE;
    }
  g_string_append_len(key_buffer, key_string, key_length);

  FilterXObject *flat_key = filterx_string_new(key_buffer->str, (gssize) MIN(key_buffer->len, G_MAXSSIZE));
  if (safe_without_json_escaping && _is_key_safe_without_json_escaping(key))
    filterx_string_mark_safe_without_json_escaping(flat_key);

  g_array_set_size(flattened_kvs, flattened_kvs->len+1);
  FilterXFunctionFlattenKV *kv = &g_array_index(flattened_kvs, FilterXFunctionFlattenKV, flattened_kvs->len-1);
  _kv_init(kv, flat_key, filterx_object_ref(value));

  g_string_truncate(key_buffer, orig_len);
  return TRUE;
}

static gboolean
_collect_dict_modifications(FilterXFunctionFlatten *self, FilterXObject *dict,
                            GArray *flattened_kvs, GPtrArray *top_level_dict_keys)
{
  GString *key_buffer = scratch_buffers_alloc();
  gpointer user_data[] =
  {
    self,
    flattened_kvs,
    top_level_dict_keys,
    key_buffer,
    GINT_TO_POINTER(TRUE),
    GINT_TO_POINTER(self->separator_safe_without_json_escaping),
    GINT_TO_POINTER(0)
  };
  return filterx_object_iter(dict, _collect_modifications_from_elem, user_data);
}

static gboolean
_remove_keys(FilterXFunctionFlatten *self, FilterXObject *dict, GPtrArray *keys)
{
  for (guint i = 0; i < keys->len; i++)
    {
      FilterXObject *key = (FilterXObject *) g_ptr_array_index(keys, i);
      if (!filterx_object_unset_key(dict, key))
        return FALSE;
    }

  return TRUE;
}

static gboolean
_add_kvs(FilterXFunctionFlatten *self, FilterXObject *dict, GArray *kvs)
{
  for (guint i = 0; i < kvs->len; i++)
    {
      FilterXFunctionFlattenKV *kv = &g_array_index(kvs, FilterXFunctionFlattenKV, i);

      /*
       * NOTE: Normally we would need to filterx_object_copy() the object
       * here to ensure we have a separate copy-on-write instance of it.
       * However, we already "own" our own a FilterXRef to it, in a different
       * location of the dict. We are basically moving that FilterXRef from one spot to another:
       *   1) removing the other ref in _remove_keys()
       *   2) adding it here
       *
       * With that said, just taking a simple object reference suffices.
       */
      gboolean success = filterx_object_set_subscript(dict, kv->key, &kv->value);

      if (!success)
        {
          filterx_eval_push_error("Failed to flatten object: Failed to set dict value", kv->key);
          return FALSE;
        }
    }

  return TRUE;
}

static gboolean
_flatten(FilterXFunctionFlatten *self, FilterXObject *dict)
{
  GArray *flattened_kvs = g_array_sized_new(FALSE, FALSE, sizeof(FilterXFunctionFlattenKV), 16);
  GPtrArray *top_level_dict_keys = g_ptr_array_sized_new(16);
  gboolean result = FALSE;

  if (!_collect_dict_modifications(self, dict, flattened_kvs, top_level_dict_keys))
    goto exit;

  if (!_remove_keys(self, dict, top_level_dict_keys))
    goto exit;

  if (!_add_kvs(self, dict, flattened_kvs))
    goto exit;

  result = TRUE;

exit:
  for (guint i = 0; i < flattened_kvs->len; i++)
    _kv_destroy(&g_array_index(flattened_kvs, FilterXFunctionFlattenKV, i));
  g_array_free(flattened_kvs, TRUE);
  g_ptr_array_free(top_level_dict_keys, TRUE);
  return result;
}

static FilterXObject *
_eval_fx_flatten(FilterXExpr *s)
{
  FilterXFunctionFlatten *self = (FilterXFunctionFlatten *) s;

  FilterXObject *obj = filterx_expr_eval_typed(self->dict_expr);
  if (!obj)
    return NULL;

  gboolean result = FALSE;

  FilterXObject *dict = filterx_ref_unwrap_rw(obj);
  if (!filterx_object_is_type(dict, &FILTERX_TYPE_NAME(mapping)))
    {
      filterx_eval_push_error_info_printf("Failed to flatten object",
                                          "Object must be a dict, got: %s",
                                          filterx_object_get_type_name(obj));
      goto exit;
    }

  result = _flatten(self, dict);

exit:
  filterx_object_unref(obj);
  return result ? filterx_boolean_new(TRUE) : NULL;
}

static void
_free(FilterXExpr *s)
{
  FilterXFunctionFlatten *self = (FilterXFunctionFlatten *) s;

  filterx_expr_unref(self->dict_expr);
  g_free(self->separator);
  filterx_function_free_method(&self->super);
}

static gboolean
_flatten_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXFunctionFlatten *self = (FilterXFunctionFlatten *) s;

  FilterXExpr **exprs[] = { &self->dict_expr };

  for (gsize i = 0; i < G_N_ELEMENTS(exprs); i++)
    {
      if (!filterx_expr_visit(s, exprs[i], f, user_data))
        return FALSE;
    }

  return TRUE;
}

static gchar *
_extract_separator_arg(FilterXFunctionArgs *args, GError **error)
{
  gboolean exists;
  gchar *value = filterx_function_args_get_named_literal_string_dup(args, "separator", &exists);
  if (!exists)
    return g_strdup(".");

  if (!value)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "separator argument must be string literal. " FILTERX_FUNC_FLATTEN_USAGE);
      return NULL;
    }
  return value;
}

static gboolean
_extract_args(FilterXFunctionFlatten *self, FilterXFunctionArgs *args, GError **error)
{
  if (filterx_function_args_len(args) != 1)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "invalid number of arguments. " FILTERX_FUNC_FLATTEN_USAGE);
      return FALSE;
    }

  self->dict_expr = filterx_function_args_get_expr(args, 0);
  g_assert(self->dict_expr);

  self->separator = _extract_separator_arg(args, error);
  if (!self->separator)
    return FALSE;
  self->separator_safe_without_json_escaping = !unsafe_utf8_is_escaping_needed(self->separator, -1, AUTF8_UNSAFE_QUOTE);

  return TRUE;
}

FilterXExpr *
filterx_function_flatten_new(FilterXFunctionArgs *args, GError **error)
{
  FilterXFunctionFlatten *self = g_new0(FilterXFunctionFlatten, 1);

  filterx_function_init_instance(&self->super, "flatten", FXE_WRITE);
  self->super.super.eval = _eval_fx_flatten;
  self->super.super.walk_children = _flatten_walk;
  self->super.super.free_fn = _free;

  if (!_extract_args(self, args, error) || !filterx_function_args_check(args, error))
    goto error;

  filterx_function_args_free(args);
  return &self->super.super;

error:
  filterx_function_args_free(args);
  filterx_expr_unref(&self->super.super);
  return NULL;
}
