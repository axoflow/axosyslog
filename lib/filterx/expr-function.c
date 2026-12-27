/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2023 Balázs Scheidler <balazs.scheidler@axoflow.com>
 * Copyright (c) 2023 shifter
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

#include "filterx/expr-function.h"
#include "filterx/filterx-named-body.h"
#include "filterx/filterx-grammar.h"
#include "filterx/filterx-globals.h"
#include "filterx/filterx-eval.h"
#include "filterx/expr-literal.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/object-null.h"
#include "plugin.h"
#include "cfg.h"
#include "mainloop.h"
#include "stats/stats-cluster-single.h"

GQuark
filterx_function_error_quark(void)
{
  return g_quark_from_static_string("filterx-function-error-quark");
}

typedef struct _FilterXSimpleFunction
{
  FilterXFunction super;
  GPtrArray *args;
  FilterXSimpleFunctionProto function_proto;
} FilterXSimpleFunction;

struct _FilterXFunctionArgs
{
  GPtrArray *positional_args;
  GHashTable *named_args;
};

void
filterx_simple_function_argument_error(FilterXExpr *s, gchar *error_info)
{
  FilterXSimpleFunction *self = (FilterXSimpleFunction *) s;

  filterx_eval_push_error_static_info(self ? self->super.function_name : "n/a", error_info);
}

static inline FilterXExpr *
_args_get_expr(FilterXFunctionArgs *self, guint64 index)
{
  /* 'retrieved' is not thread-safe */
  main_loop_assert_main_thread();

  if (self->positional_args->len <= index)
    return NULL;

  FilterXFunctionArg *arg = g_ptr_array_index(self->positional_args, index);
  arg->retrieved = TRUE;
  return (FilterXExpr *) arg->value;
}

static FilterXObject *
_get_arg_object(FilterXSimpleFunction *self, guint64 index)
{
  FilterXExpr *expr = g_ptr_array_index(self->args, index);
  if (!expr)
    return NULL;

  return filterx_expr_eval_typed(expr);
}

static gboolean
_simple_function_eval_args(FilterXSimpleFunction *self, FilterXObject **args, gsize *args_len)
{
  gsize n = *args_len;
  for (gsize i = 0; i < n; i++)
    {
      if ((args[i] = _get_arg_object(self, i)) == NULL)
        {
          *args_len = i;
          return FALSE;
        }
    }
  *args_len = n;
  return TRUE;
}

static void
_simple_function_free_args(FilterXObject *args[], gsize args_len)
{
  for (gsize i = 0; i < args_len; i++)
    filterx_object_unref(args[i]);
}

static FilterXObject *
_simple_eval(FilterXExpr *s)
{
  FilterXSimpleFunction *self = (FilterXSimpleFunction *) s;
  gsize args_len = self->args->len;
  /* a zero-length VLA is undefined, and functions without arguments are common */
  FilterXObject *args[MAX(self->args->len, 1)];
  FilterXObject *res = NULL;

  if (_simple_function_eval_args(self, args, &args_len))
    {
      res = self->function_proto(s, args, args_len);
    }

  _simple_function_free_args(args, args_len);
  return res;
}

static void
_simple_free(FilterXExpr *s)
{
  FilterXSimpleFunction *self = (FilterXSimpleFunction *) s;
  g_ptr_array_free(self->args, TRUE);
  filterx_function_free_method(&self->super);
}

static inline gboolean
_simple_process_args(FilterXSimpleFunction *self, FilterXFunctionArgs *args, GError **error)
{
  guint64 len = filterx_function_args_len(args);

  for (guint64 i = 0; i < len; i++)
    {
      FilterXExpr *expr = filterx_function_args_get_expr(args, i);
      if (!expr)
        {
          g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_UNEXPECTED_ARGS, "can't get argument");
          return FALSE;
        }

      g_ptr_array_add(self->args, expr);
    }

  return TRUE;
}

gboolean
_simple_function_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXSimpleFunction *self = (FilterXSimpleFunction *) s;

  for (guint64 i = 0; i < self->args->len; i++)
    {
      FilterXExpr **arg = (FilterXExpr **) &g_ptr_array_index(self->args, i);

      if (!filterx_expr_visit(s, arg, f, user_data))
        return FALSE;
    }

  return TRUE;
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

__attribute__((used))
FilterXObject *
fx_jit_do_simple_function(FilterXSimpleFunctionProto fn, FilterXExpr *expr,
                          FilterXObject **args, gsize args_len)
{
  FilterXObject *res = NULL;
  gboolean all_ok = TRUE;

  for (gsize i = 0; i < args_len; i++)
    {
      if (!args[i])
        {
          all_ok = FALSE;
          break;
        }
    }

  if (all_ok)
    res = fn(expr, args, args_len);

  for (gsize i = 0; i < args_len; i++)
    filterx_object_unref(args[i]);

  return res;
}

static FilterXIRValue
_simple_function_compile(FilterXExpr *s, FilterXJIT *jit)
{
  FilterXSimpleFunction *self = (FilterXSimpleFunction *) s;
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);

  gsize args_len = self->args->len;
  LLVMValueRef args_ptr;

  if (args_len > 0)
    {
      args_ptr = LLVMBuildArrayAlloca(ir, ffi->ptr_ty, LLVMConstInt(ffi->i64_ty, args_len, FALSE), "simple_args");
      for (gsize i = 0; i < args_len; i++)
        {
          FilterXExpr *arg_expr = g_ptr_array_index(self->args, i);
          LLVMValueRef arg_val = filterx_expr_compile_or_eval_typed(arg_expr, jit);
          LLVMValueRef idx = LLVMConstInt(ffi->i64_ty, i, FALSE);
          LLVMValueRef slot = LLVMBuildGEP2(ir, ffi->ptr_ty, args_ptr, &idx, 1, "");
          LLVMBuildStore(ir, arg_val, slot);
        }
    }
  else
    {
      args_ptr = LLVMConstNull(ffi->ptr_ty);
    }

  FilterXIRValue call_args[] =
  {
    fx_jit_emit_const_ptr(jit, self->function_proto),
    fx_jit_emit_const_ptr(jit, s),
    args_ptr,
    LLVMConstInt(ffi->i64_ty, args_len, FALSE),
  };
  FilterXIRType param_tys[] = { ffi->ptr_ty, ffi->ptr_ty, ffi->ptr_ty, ffi->i64_ty };
  return fx_jit_emit_extern_call(jit, "fx_jit_do_simple_function", ffi->ptr_ty, param_tys, call_args, 4);
}

#endif

FilterXExpr *
filterx_simple_function_new(const gchar *function_name, FilterXFunctionArgs *args,
                            FilterXSimpleFunctionProto function_proto, GError **error)
{
  FilterXSimpleFunction *self = g_new0(FilterXSimpleFunction, 1);

  filterx_function_init_instance(&self->super, function_name, FXE_READ);
  self->super.super.eval = _simple_eval;
  self->super.super.walk_children = _simple_function_walk;
  self->super.super.free_fn = _simple_free;
#if SYSLOG_NG_ENABLE_JIT
  self->super.super.compile = _simple_function_compile;
#endif
  self->function_proto = function_proto;

  self->args = g_ptr_array_new_full(filterx_function_args_len(args), (GDestroyNotify) filterx_expr_unref);
  if (!_simple_process_args(self, args, error) ||
      !filterx_function_args_check(args, error))
    goto error;

  filterx_function_args_free(args);
  return &self->super.super;

error:
  filterx_function_args_free(args);
  filterx_expr_unref(&self->super.super);
  return NULL;
}

FilterXExpr *
filterx_function_optimize_method(FilterXFunction *s)
{
  return NULL;
}

gboolean
filterx_function_init_method(FilterXFunction *s, GlobalConfig *cfg)
{
  return filterx_expr_init_method(&s->super, cfg);
}

void
filterx_function_deinit_method(FilterXFunction *s, GlobalConfig *cfg)
{
  filterx_expr_deinit_method(&s->super, cfg);
}

void
filterx_function_free_method(FilterXFunction *s)
{
  g_free(s->function_name);
  filterx_expr_free_method(&s->super);
}

static FilterXExpr *
_function_optimize(FilterXExpr *s)
{
  FilterXFunction *self = (FilterXFunction *) s;
  return filterx_function_optimize_method(self);
}

static gboolean
_function_init(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXFunction *self = (FilterXFunction *) s;
  return filterx_function_init_method(self, cfg);
}

static void
_function_deinit(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXFunction *self = (FilterXFunction *) s;
  return filterx_function_deinit_method(self, cfg);
}

static void
_function_free(FilterXExpr *s)
{
  FilterXFunction *self = (FilterXFunction *) s;
  filterx_function_free_method(self);
}

#if SYSLOG_NG_ENABLE_JIT
/* Unconditional: FXE_WRITE does not tell which argument is changed, and an argument may have it as well.
 * Infer before opening, so an argument keeps the static type it had at the call.
 * A subclass installing its own infer_types replaces this hook and must then open what it
 * mutates itself. */
static void
_function_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  filterx_expr_infer_types_default(s, env);
  filterx_type_env_open_arguments(env, s);
}
#endif

void
filterx_function_init_instance(FilterXFunction *s, const gchar *function_name, FilterXEffect effects)
{
  filterx_expr_init_instance(&s->super, "function", effects);
  s->function_name = g_strdup_printf("%s()", function_name);
  s->super.optimize = _function_optimize;
  s->super.init = _function_init;
  s->super.deinit = _function_deinit;
  s->super.name = s->function_name;
  s->super.free_fn = _function_free;
#if SYSLOG_NG_ENABLE_JIT
  s->super.infer_types = _function_infer_types;
#endif
}

/* Takes reference of value */
FilterXFunctionArg *
filterx_function_arg_new(const gchar *name, FilterXExpr *value)
{
  FilterXFunctionArg *self = g_new0(FilterXFunctionArg, 1);

  self->name = g_strdup(name);
  self->value = value;

  return self;
}

void
filterx_function_arg_free(FilterXFunctionArg *self)
{
  g_free(self->name);
  filterx_expr_unref(self->value);
  g_free(self);
}

/* Takes reference of positional_args. */
FilterXFunctionArgs *
filterx_function_args_new(GList *args, GError **error)
{
  FilterXFunctionArgs *self = g_new0(FilterXFunctionArgs, 1);

  self->named_args = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify) filterx_function_arg_free);
  self->positional_args = g_ptr_array_new_full(8, (GDestroyNotify) filterx_function_arg_free);

  gboolean has_named = FALSE;
  GList *elem = args;
  for (; elem; elem = elem->next)
    {
      FilterXFunctionArg *arg = (FilterXFunctionArg *) elem->data;
      if (!arg->name)
        {
          if (has_named)
            {
              g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                          "cannot set positional argument after a named argument");
              filterx_function_args_free(self);
              self = NULL;
              break;
            }
          g_ptr_array_add(self->positional_args, arg);
        }
      else
        {
          g_hash_table_insert(self->named_args, g_strdup(arg->name), arg);
          has_named = TRUE;
        }
    }

  for (; elem; elem = elem->next)
    filterx_function_arg_free((FilterXFunctionArg *) elem->data);
  g_list_free(args);
  return self;
}

guint64
filterx_function_args_len(FilterXFunctionArgs *self)
{
  return self->positional_args->len;
}

gboolean
filterx_function_args_empty(FilterXFunctionArgs *self)
{
  return self->positional_args->len == 0 && g_hash_table_size(self->named_args) == 0;
}

FilterXExpr *
filterx_function_args_get_expr(FilterXFunctionArgs *self, guint64 index)
{
  return filterx_expr_ref(_args_get_expr(self, index));
}

static const gchar *
_get_literal_string_from_expr(FilterXExpr *expr, gsize *len)
{
  FilterXObject *obj = NULL;
  const gchar *str = NULL;

  if (!filterx_expr_is_literal(expr))
    goto error;

  obj = filterx_literal_get_value(expr);
  if (!obj)
    goto error;

  gsize str_len = 0;
  /* Literal message values don't exist, so we don't need to use the extractor. */
  str = filterx_string_get_value_ref_and_assert_nul(obj, &str_len);

  if (len)
    *len = str_len;

  /*
   * We can unref both obj and expr, the underlying string will be kept alive as long as the literal expr is alive,
   * which is kept alive in either in the positional or named args container.
   */

error:
  filterx_object_unref(obj);
  return str;
}

FilterXObject *
filterx_function_args_get_literal_object(FilterXFunctionArgs *self, guint64 index)
{
  FilterXExpr *expr = _args_get_expr(self, index);
  if (!expr)
    return NULL;

  if (!filterx_expr_is_literal(expr))
    return NULL;

  return filterx_literal_get_value(expr);
}

const gchar *
filterx_function_args_get_literal_string(FilterXFunctionArgs *self, guint64 index, gsize *len)
{
  FilterXExpr *expr = _args_get_expr(self, index);
  if (!expr)
    return NULL;

  return _get_literal_string_from_expr(expr, len);
}

gchar *
filterx_function_args_get_literal_string_dup(FilterXFunctionArgs *self, guint64 index)
{
  gsize len;
  const gchar *value = filterx_function_args_get_literal_string(self, index, &len);
  if (!value)
    return NULL;

  return g_strndup(value, len);
}

gboolean
filterx_function_args_is_literal_null(FilterXFunctionArgs *self, guint64 index)
{
  FilterXExpr *expr = _args_get_expr(self, index);
  if (!expr)
    return FALSE;

  if (!filterx_expr_is_literal(expr))
    return FALSE;

  FilterXObject *obj = filterx_literal_get_value(expr);
  if (!obj)
    return FALSE;

  gboolean is_literal_null = filterx_object_is_type(obj, &FILTERX_TYPE_NAME(null));
  filterx_object_unref(obj);

  return is_literal_null;
}

FilterXExpr *
_args_get_named_expr(FilterXFunctionArgs *self, const gchar *name)
{
  /* 'retrieved' is not thread-safe */
  main_loop_assert_main_thread();

  FilterXFunctionArg *arg = g_hash_table_lookup(self->named_args, name);
  if (!arg)
    return NULL;
  arg->retrieved = TRUE;
  return arg->value;
}

FilterXExpr *
filterx_function_args_get_named_expr(FilterXFunctionArgs *self, const gchar *name)
{
  return filterx_expr_ref(_args_get_named_expr(self, name));
}

FilterXObject *
filterx_function_args_get_named_literal_object(FilterXFunctionArgs *self, const gchar *name, gboolean *exists)
{
  FilterXExpr *expr = _args_get_named_expr(self, name);
  *exists = !!expr;
  if (!expr)
    return NULL;

  if (!filterx_expr_is_literal(expr))
    return NULL;

  return filterx_literal_get_value(expr);
}

const gchar *
filterx_function_args_get_named_literal_string(FilterXFunctionArgs *self, const gchar *name, gsize *len,
                                               gboolean *exists)
{
  FilterXExpr *expr = _args_get_named_expr(self, name);
  *exists = !!expr;
  if (!expr)
    return NULL;

  return _get_literal_string_from_expr(expr, len);
}

gchar *
filterx_function_args_get_named_literal_string_dup(FilterXFunctionArgs *self, const gchar *name, gboolean *exists)
{
  gsize len;
  const gchar *value = filterx_function_args_get_named_literal_string(self, name, &len, exists);
  if (!value)
    return NULL;

  return g_strndup(value, len);
}

gboolean
filterx_function_args_get_named_literal_boolean(FilterXFunctionArgs *self, const gchar *name, gboolean *exists,
                                                gboolean *error)
{
  GenericNumber gn = filterx_function_args_get_named_literal_generic_number(self, name, exists, error);
  if (!(*exists) || *error)
    return 0;

  if (gn.type != GN_INT64)
    {
      *error = TRUE;
      return 0;
    }

  return !!gn_as_int64(&gn);
}

gint64
filterx_function_args_get_named_literal_integer(FilterXFunctionArgs *self, const gchar *name, gboolean *exists,
                                                gboolean *error)
{
  GenericNumber gn = filterx_function_args_get_named_literal_generic_number(self, name, exists, error);
  if (!(*exists) || *error)
    return 0;

  if (gn.type != GN_INT64)
    {
      *error = TRUE;
      return 0;
    }

  return gn_as_int64(&gn);
}

gdouble
filterx_function_args_get_named_literal_double(FilterXFunctionArgs *self, const gchar *name, gboolean *exists,
                                               gboolean *error)
{
  GenericNumber gn = filterx_function_args_get_named_literal_generic_number(self, name, exists, error);
  if (!(*exists) || *error)
    return 0;

  if (gn.type != GN_DOUBLE)
    {
      *error = TRUE;
      return 0;
    }

  return gn_as_double(&gn);
}

GenericNumber
filterx_function_args_get_named_literal_generic_number(FilterXFunctionArgs *self, const gchar *name, gboolean *exists,
                                                       gboolean *error)
{
  *error = FALSE;
  GenericNumber value;
  gn_set_nan(&value);

  FilterXExpr *expr = _args_get_named_expr(self, name);
  *exists = !!expr;
  if (!expr)
    return value;

  FilterXObject *obj = NULL;

  if (!filterx_expr_is_literal(expr))
    goto error;

  obj = filterx_literal_get_value(expr);
  if (!obj)
    goto error;

  if (!filterx_object_is_type(obj, &FILTERX_TYPE_NAME(primitive)))
    goto error;

  /* Literal message values don't exist, so we don't need to use the extractor. */
  value = filterx_primitive_get_value(obj);
  goto success;

error:
  *error = TRUE;
success:
  filterx_object_unref(obj);
  return value;
}

gboolean
filterx_function_args_check(FilterXFunctionArgs *self, GError **error)
{
  for (gint i = 0; i < self->positional_args->len; i++)
    {
      FilterXFunctionArg *arg = g_ptr_array_index(self->positional_args, i);

      /* The function must retrieve all positional arguments and indicate an
       * error if there are too many or too few of them.  If the function
       * did not touch all such arguments, that's a programming error
       */
      g_assert(arg->retrieved);
    }
  GHashTableIter iter;
  g_hash_table_iter_init(&iter, self->named_args);

  gpointer k, v;
  while (g_hash_table_iter_next(&iter, &k, &v))
    {
      const gchar *name = k;
      FilterXFunctionArg *arg = v;

      if (!arg->retrieved)
        {
          g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_UNEXPECTED_ARGS,
                      "unexpected argument \"%s\"", name);
          return FALSE;
        }
    }
  return TRUE;
}

void
filterx_function_args_free(FilterXFunctionArgs *self)
{
  /* I had an assert here that aborted if filterx_function_args_check() was
   * not called.  Unfortunately that needs further work, so I removed it:
   * simple functions may not be evaluated at all, and in those cases their
   * arguments will never be checked. */

  g_ptr_array_free(self->positional_args, TRUE);
  g_hash_table_unref(self->named_args);
  g_free(self);
}


static FilterXSimpleFunctionProto
_lookup_simple_function(GlobalConfig *cfg, const gchar *function_name)
{
  // Checking filterx builtin functions first
  FilterXSimpleFunctionProto f = filterx_builtin_simple_function_lookup(function_name);
  if (f)
    return f;

  // fallback to plugin lookup
  Plugin *p = cfg_find_plugin(cfg, LL_CONTEXT_FILTERX_SIMPLE_FUNC, function_name);
  if (!p)
    return NULL;

  return plugin_construct(p);
}

static FilterXFunctionCtor
_lookup_function(GlobalConfig *cfg, const gchar *function_name)
{
  // Checking filterx builtin functions first
  FilterXFunctionCtor ctor = filterx_builtin_function_ctor_lookup(function_name);
  if (ctor)
    return ctor;

  // fallback to plugin lookup
  Plugin *p = cfg_find_plugin(cfg, LL_CONTEXT_FILTERX_FUNC, function_name);
  if (!p)
    return NULL;

  return plugin_construct(p);
}

gboolean
filterx_function_exists(GlobalConfig *cfg, const gchar *function_name)
{
  PluginContext *plugin_context = &cfg->plugin_context;

  return filterx_builtin_function_exists(function_name) ||
         plugin_is_plugin_available(plugin_context, LL_CONTEXT_FILTERX_FUNC, function_name) ||
         plugin_is_plugin_available(plugin_context, LL_CONTEXT_FILTERX_SIMPLE_FUNC, function_name) ||
         plugin_is_plugin_available(plugin_context, LL_CONTEXT_FILTERX_GEN_FUNC, function_name);
}

static FilterXExpr *
_lookup_named_body(GlobalConfig *cfg, const gchar *function_name, FilterXFunctionArgs *args, GError **error)
{
  FilterXNamedBody *body = filterx_named_body_lookup(cfg, function_name);
  if (!body)
    return NULL;

  if (filterx_function_args_len(args) > 0)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_UNEXPECTED_ARGS,
                  "FilterX bodies take no arguments");
      return NULL;
    }
  return filterx_named_body_call_new(body);
}

/* NOTE: takes the reference of "args_list" */
FilterXExpr *
filterx_function_lookup(GlobalConfig *cfg, const gchar *function_name, GList *args_list, GError **error)
{
  FilterXFunctionArgs *args = filterx_function_args_new(args_list, error);
  if (!args)
    return NULL;

  FilterXSimpleFunctionProto f = _lookup_simple_function(cfg, function_name);
  if (f)
    return filterx_simple_function_new(function_name, args, f, error);

  FilterXFunctionCtor ctor = _lookup_function(cfg, function_name);
  if (ctor)
    return ctor(args, error);

  if (filterx_named_body_lookup(cfg, function_name))
    {
      FilterXExpr *call = _lookup_named_body(cfg, function_name, args, error);
      filterx_function_args_free(args);
      return call;
    }

  filterx_function_args_free(args);
  g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_FUNCTION_NOT_FOUND, "function not found");
  return NULL;
}
