/*
 * Copyright (c) 2023 Axoflow
 * Copyright (c) 2024 Attila Szakacs
 * Copyright (c) 2024 shifter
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

#include "filterx/func-unset-empties.h"
#include "filterx/object-extractor.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/object-null.h"
#include "filterx/filterx-mapping.h"
#include "filterx/filterx-sequence.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-globals.h"
#include "filterx/func-flags.h"
#include "filterx/expr-literal-container.h"
#include "filterx/expr-literal.h"
#include "filterx/filterx-plist.h"

#define FILTERX_FUNC_UNSET_EMPTIES_USAGE "Usage: unset_empties(object, " \
FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_RECURSIVE"=bool, " \
FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_IGNORECASE"=bool, " \
FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS"=[objects...], " \
FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_REPLACEMENT"=str);"

DEFINE_FUNC_FLAGS(FilterXFunctionUnsetEmptiesFlags,
                  FILTERX_FUNC_UNSET_EMPTIES_FLAG_RECURSIVE,
                  FILTERX_FUNC_UNSET_EMPTIES_FLAG_IGNORECASE,
                  FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_NULL,
                  FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_STRING,
                  FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_LIST,
                  FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_DICT
                 );

typedef struct FilterXFunctionUnsetEmpties_
{
  FilterXFunction super;
  FilterXExpr *object_expr;
  FilterXObjectList targets;
  FilterXObject *replacement;
  guint64 flags;
} FilterXFunctionUnsetEmpties;

static gboolean _process_dict(FilterXFunctionUnsetEmpties *self, FilterXObject *obj, gint depth);
static gboolean _process_list(FilterXFunctionUnsetEmpties *self, FilterXObject *obj, gint depth);

#define UNSET_EMPTIES_STACK_KEYS (1024)
#define UNSET_EMPTIES_MAX_DEPTH (128)

typedef int (*str_cmp_fn)(const char *, const char *, size_t len);

static inline gboolean
_string_compare(FilterXFunctionUnsetEmpties *self, FilterXObject *obj, const gchar *str, gsize str_len,
                str_cmp_fn cmp_fn)
{
  guint num_targets = filterx_pointer_list_get_length(&self->targets);
  for (guint i = 0; i < num_targets; i++)
    {
      FilterXObject *target_object = filterx_object_list_index_fast(&self->targets, i);
      if (target_object == obj)
        return TRUE;

      /* we already checked the type, safe to cast */
      FilterXString *target = (FilterXString *) target_object;
      if (target->str_len == str_len && cmp_fn(str, target->str, str_len) == 0)
        return TRUE;
    }
  return FALSE;
}

static gboolean
_should_unset_string(FilterXFunctionUnsetEmpties *self, FilterXObject *obj)
{
  gsize str_len = 0;
  const gchar *str = NULL;
  if (!filterx_object_extract_string_ref(obj, &str, &str_len))
    return FALSE;
  g_assert(str);

  if (check_flag(self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_STRING) && (str_len == 0))
    return TRUE;

  if (check_flag(self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_IGNORECASE))
    {
      gboolean result = _string_compare(self, obj, str, str_len, strncasecmp);
      return result;
    }
  return _string_compare(self, obj, str, str_len, (str_cmp_fn) memcmp);
}

static gboolean
_should_unset(FilterXFunctionUnsetEmpties *self, FilterXObject *obj)
{
  if (check_flag(self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_NULL) &&
      filterx_object_is_type(obj, &FILTERX_TYPE_NAME(null)))
    return TRUE;

  if ((check_flag(self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_LIST) &&
       filterx_object_is_type(obj, &FILTERX_TYPE_NAME(sequence))) ||
      (check_flag(self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_DICT) &&
       filterx_object_is_type(obj, &FILTERX_TYPE_NAME(mapping))))
    {
      guint64 len;
      filterx_object_len(obj, &len);
      return len == 0;
    }
  return _should_unset_string(self, obj);
}

/* Also unsets inner dicts' and lists' values is recursive is set. */
static gboolean
_add_key_to_unset_list_if_needed(FilterXObject *key, FilterXObject *value, gpointer user_data)
{
  FilterXFunctionUnsetEmpties *self = ((gpointer *) user_data)[0];
  guint64 len = GPOINTER_TO_UINT(((gpointer *)user_data)[1]);
  guint64 *num = ((gpointer *)user_data)[2];
  FilterXObject **keys_to_unset = ((gpointer *) user_data)[3];

  gint depth = GPOINTER_TO_INT(((gpointer *) user_data)[4]);

  value = filterx_ref_unwrap_rw(value);
  if (check_flag(self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_RECURSIVE) && depth < UNSET_EMPTIES_MAX_DEPTH)
    {
      if (filterx_object_is_type(value, &FILTERX_TYPE_NAME(mapping)) && !_process_dict(self, value, depth + 1))
        return FALSE;
      if (filterx_object_is_type(value, &FILTERX_TYPE_NAME(sequence)) && !_process_list(self, value, depth + 1))
        return FALSE;
    }

  if (!_should_unset(self, value))
    return TRUE;

  g_assert(*num < len);
  keys_to_unset[*num] = filterx_object_ref(key);
  (*num)++;
  return TRUE;
}

static gboolean
_process_dict(FilterXFunctionUnsetEmpties *self, FilterXObject *obj, gint depth)
{
  guint64 len, num = 0;
  filterx_object_len(obj, &len);

  gboolean heap = len > UNSET_EMPTIES_STACK_KEYS;
  FilterXObject **keys_to_unset = heap ? g_new(FilterXObject *, len) : g_alloca(sizeof(FilterXObject *) * len);

  gpointer user_data[] = { self, GINT_TO_POINTER(len), &num, keys_to_unset, GINT_TO_POINTER(depth) };
  gboolean success = filterx_object_iter(obj, _add_key_to_unset_list_if_needed, user_data);

  for (gint i = 0; i < num; i++)
    {
      FilterXObject *key = keys_to_unset[i];
      if (self->replacement)
        {
          if (!filterx_object_set_subscript(obj, key, &self->replacement))
            success = FALSE;
        }
      else
        {
          if (!filterx_object_unset_key(obj, key))
            success = FALSE;
        }
      filterx_object_unref(key);
    }

  if (heap)
    g_free(keys_to_unset);
  return success;
}

static gboolean
_process_list(FilterXFunctionUnsetEmpties *self, FilterXObject *obj, gint depth)
{
  guint64 len;
  filterx_object_len(obj, &len);
  if (len == 0)
    return TRUE;

  for (gint64 i = ((gint64) len) - 1; i >= 0; i--)
    {
      FilterXObject *elem = filterx_sequence_get_subscript(obj, i);
      FilterXObject *elem_unwrapped = filterx_ref_unwrap_rw(elem);

      if (check_flag(self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_RECURSIVE) && depth < UNSET_EMPTIES_MAX_DEPTH)
        {
          if (filterx_object_is_type(elem_unwrapped, &FILTERX_TYPE_NAME(mapping))
              && !_process_dict(self, elem_unwrapped, depth + 1))
            {
              filterx_object_unref(elem);
              return FALSE;
            }
          if (filterx_object_is_type(elem_unwrapped, &FILTERX_TYPE_NAME(sequence))
              && !_process_list(self, elem_unwrapped, depth + 1))
            {
              filterx_object_unref(elem);
              return FALSE;
            }
        }

      if (_should_unset(self, elem_unwrapped))
        {
          if (self->replacement)
            {
              if (!filterx_sequence_set_subscript(obj, i, &self->replacement))
                {
                  filterx_object_unref(elem);
                  return FALSE;
                }
            }
          else if (!filterx_sequence_unset(obj, i))
            {
              filterx_object_unref(elem);
              return FALSE;
            }
        }

      filterx_object_unref(elem);
    }

  return TRUE;
}

static FilterXObject *
_eval_fx_unset_empties(FilterXExpr *s)
{
  FilterXFunctionUnsetEmpties *self = (FilterXFunctionUnsetEmpties *) s;

  FilterXObject *obj = filterx_expr_eval(self->object_expr);
  if (!obj)
    {
      return NULL;
    }

  gboolean success = FALSE;
  FilterXObject *obj_unwrapped = filterx_ref_unwrap_rw(obj);
  if (filterx_object_is_type(obj_unwrapped, &FILTERX_TYPE_NAME(mapping)))
    success = _process_dict(self, obj_unwrapped, 0);
  else if (filterx_object_is_type(obj_unwrapped, &FILTERX_TYPE_NAME(sequence)))
    success = _process_list(self, obj_unwrapped, 0);
  else
    filterx_eval_push_error("Object must be dict or list. " FILTERX_FUNC_UNSET_EMPTIES_USAGE, obj);

  filterx_object_unref(obj);
  return success ? filterx_boolean_new(TRUE) : NULL;
}

static void
_free(FilterXExpr *s)
{
  FilterXFunctionUnsetEmpties *self = (FilterXFunctionUnsetEmpties *) s;

  filterx_object_list_clear(&self->targets);
  filterx_expr_unref(self->object_expr);
  filterx_object_unref(self->replacement);
  filterx_function_free_method(&self->super);
}

static FilterXExpr *
_extract_object_expr(FilterXFunctionArgs *args, GError **error)
{
  FilterXExpr *object_expr = filterx_function_args_get_expr(args, 0);
  if (!object_expr)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "argument must be set: object. " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
      return NULL;
    }

  return object_expr;
}

static gboolean
_extract_optional_arg_recursive(FilterXFunctionUnsetEmpties *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists, eval_error;
  gboolean value = filterx_function_args_get_named_literal_boolean(args, FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_RECURSIVE,
                   &exists, &eval_error);
  if (!exists)
    return TRUE;

  if (eval_error)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_RECURSIVE" argument must be boolean literal. " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
      return FALSE;
    }

  set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_RECURSIVE, value);

  return TRUE;
}

static gboolean
_extract_optional_arg_ignorecase(FilterXFunctionUnsetEmpties *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists, eval_error;
  gboolean value = filterx_function_args_get_named_literal_boolean(args, FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_IGNORECASE,
                   &exists, &eval_error);
  if (!exists)
    return TRUE;

  if (eval_error)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_IGNORECASE" argument must be boolean literal. " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
      return FALSE;
    }

  set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_IGNORECASE, value);

  return TRUE;
}


static gboolean
_extract_optional_arg_replacement(FilterXFunctionUnsetEmpties *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists;
  FilterXObject *value = filterx_function_args_get_named_literal_object(args,
                         FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_REPLACEMENT, &exists);
  if (!exists)
    return TRUE;
  if (!value)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_REPLACEMENT" argument must be literal. " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
      return FALSE;
    }

  self->replacement = value;
  return TRUE;
}

static gboolean
_handle_target_object(FilterXFunctionUnsetEmpties *self, FilterXObject *target, GError **error)
{
  g_assert(target);
  target = filterx_ref_unwrap_ro(target);

  if (filterx_object_is_type(target, &FILTERX_TYPE_NAME(null)))
    set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_NULL, TRUE);
  else if (filterx_object_is_type(target, &FILTERX_TYPE_NAME(sequence)))
    {
      guint64 len;
      g_assert(filterx_object_len(target, &len));
      if (len != 0)
        {
          g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                      FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS" argument list must be empty! " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
          return FALSE;
        }
      set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_LIST, TRUE);
    }
  else if (filterx_object_is_type(target, &FILTERX_TYPE_NAME(mapping)))
    {
      guint64 len;
      g_assert(filterx_object_len(target, &len));
      if (len != 0)
        {
          g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                      FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS" argument dict must be empty! " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
          return FALSE;
        }
      set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_DICT, TRUE);
    }
  else if (filterx_object_is_type(target, &FILTERX_TYPE_NAME(string)))
    {
      guint64 len;
      g_assert(filterx_object_len(target, &len));
      if (len == 0)
        {
          set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_STRING, TRUE);
          return TRUE;
        }
      filterx_object_list_add_ref(&self->targets, filterx_object_ref(target));
    }
  else
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS" has unknown target type: %s",
                  filterx_object_get_type_name(target));
      return FALSE;
    }
  return TRUE;
}

static gboolean
_target_iterator(gsize index, FilterXExpr *value, gpointer user_data)
{
  FilterXFunctionUnsetEmpties *self = ((gpointer *) user_data)[0];
  GError **error = ((gpointer *) user_data)[1];

  if (filterx_expr_is_literal(value))
    {
      FilterXObject *target = filterx_literal_get_value(value);

      gboolean res = _handle_target_object(self, target, error);
      filterx_object_unref(target);
      return res;
    }
  else if (filterx_expr_is_literal_container(value))
    {
      gboolean empty = filterx_literal_container_len(value) == 0;
      if (!empty)
        {
          g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                      FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS" argument list/dict must be empty! " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
          return FALSE;
        }
      if (filterx_expr_is_literal_list(value))
        set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_LIST, TRUE);
      else if (filterx_expr_is_literal_dict(value))
        set_flag(&self->flags, FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_DICT, TRUE);
      else
        {
          g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                      FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS" argument must be a list or a dict! " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
          return FALSE;
        }
      return TRUE;
    }
  else
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS" list members must be literals!" FILTERX_FUNC_UNSET_EMPTIES_USAGE);
      return FALSE;
    }
}

static gboolean
_extract_target_objects(FilterXFunctionUnsetEmpties *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists;
  FilterXExpr *targets = filterx_function_args_get_named_expr(args,
                                                              FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS);
  exists = !!targets;

  if (!exists)
    return TRUE;

  if (!filterx_expr_is_literal_list(targets))
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  FILTERX_FUNC_UNSET_EMPTIES_ARG_NAME_TARGETS" argument must be literal list. " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
      return FALSE;
    }

  guint64 num_targets = filterx_literal_container_len(targets);
  if (num_targets > 0)
    reset_flags(&self->flags, self->flags & (FLAG_VAL(FILTERX_FUNC_UNSET_EMPTIES_FLAG_IGNORECASE) |
                                             FLAG_VAL(FILTERX_FUNC_UNSET_EMPTIES_FLAG_RECURSIVE)));

  gpointer user_data[] = { self, error };
  gboolean result = TRUE;
  if (!filterx_literal_list_foreach(targets, _target_iterator, user_data))
    result = FALSE;
  filterx_expr_unref(targets);
  return result;
}

static gboolean
_extract_args(FilterXFunctionUnsetEmpties *self, FilterXFunctionArgs *args, GError **error)
{
  if (filterx_function_args_len(args) != 1)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "invalid number of arguments. " FILTERX_FUNC_UNSET_EMPTIES_USAGE);
      return FALSE;
    }

  self->object_expr = _extract_object_expr(args, error);
  if (!self->object_expr)
    return FALSE;

  if (!_extract_optional_arg_recursive(self, args, error))
    return FALSE;

  if (!_extract_optional_arg_ignorecase(self, args, error))
    return FALSE;

  if (!_extract_optional_arg_replacement(self, args, error))
    return FALSE;

  if (!_extract_target_objects(self, args, error))
    return FALSE;


  return TRUE;
}

static gboolean
_unset_empties_init(FilterXExpr *s, GlobalConfig *cfg)
{

  FilterXFunctionUnsetEmpties *self = (FilterXFunctionUnsetEmpties *) s;
  filterx_object_list_seal(&self->targets);
  return filterx_expr_init_method(s, cfg);
}

static gboolean
_unset_empties_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXFunctionUnsetEmpties *self = (FilterXFunctionUnsetEmpties *) s;

  FilterXExpr **exprs[] = { &self->object_expr };

  for (gsize i = 0; i < G_N_ELEMENTS(exprs); i++)
    {
      if (!filterx_expr_visit(s, exprs[i], f, user_data))
        return FALSE;
    }

  return TRUE;
}

FilterXExpr *
filterx_function_unset_empties_new(FilterXFunctionArgs *args, GError **error)
{
  FilterXFunctionUnsetEmpties *self = filterx_expr_alloc(FilterXFunctionUnsetEmpties);
  filterx_function_init_instance(&self->super, "unset_empties", FXE_WRITE);
  self->super.super.eval = _eval_fx_unset_empties;
  self->super.super.init = _unset_empties_init;
  self->super.super.walk_children = _unset_empties_walk;
  self->super.super.free_fn = _free;
  filterx_object_list_init(&self->targets);

  /* everything is enabled except ignorecase */
  reset_flags(&self->flags,
              FLAG_VAL(FILTERX_FUNC_UNSET_EMPTIES_FLAG_RECURSIVE) |
              FLAG_VAL(FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_NULL) |
              FLAG_VAL(FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_STRING) |
              FLAG_VAL(FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_LIST) |
              FLAG_VAL(FILTERX_FUNC_UNSET_EMPTIES_FLAG_REPLACE_EMPTY_DICT)
             );

  if (!_extract_args(self, args, error) ||
      !filterx_function_args_check(args, error))
    goto error;

  filterx_function_args_free(args);
  return &self->super.super;

error:
  filterx_function_args_free(args);
  filterx_expr_unref(&self->super.super);
  return NULL;
}
