/*
 * Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
 * Copyright (c) 2026 Axoflow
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

#include "filterx/filterx-named-body.h"
#include "filterx/filterx-config.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-type-inference.h"
#include "filterx/filterx-type-inference-private.h"
#include "filterx/filterx-access-path.h"
#include "filterx/expr-function.h"
#include "filterx/object-primitive.h"
#include "cfg.h"

struct _FilterXNamedBody
{
  gint ref_cnt;
  gchar *name;
  FilterXExpr *block;
  FilterXScopeVariableLayout *layout;
  /* the variables of layout a call may commit to its caller: the floating
   * ones that are not declared are local to the body */
  FilterXVariableHandle *committed_handles;
  guint32 num_committed_handles;
  /* the number of initialized calls and filterx pipes referencing the body,
   * the body is initialized while > 0 */
  gint init_count;
  gboolean initializing;
  /* one that may suspend a call to the body, directly in the body or in one
   * it calls: borrowed, NULL if there is none */
  FilterXExpr *suspending_expr;
};

static gboolean
_is_valid_name(const gchar *name)
{
  if (!g_ascii_isalpha(name[0]) && name[0] != '_')
    return FALSE;

  for (const gchar *p = name + 1; *p; p++)
    {
      if (!g_ascii_isalnum(*p) && *p != '_')
        return FALSE;
    }
  return TRUE;
}

static FilterXNamedBody *
_named_body_new(const gchar *name, FilterXExpr *block)
{
  FilterXNamedBody *self = g_new0(FilterXNamedBody, 1);

  self->ref_cnt = 1;
  self->name = g_strdup(name);
  self->block = block;
  return self;
}

FilterXNamedBody *
filterx_named_body_ref(FilterXNamedBody *self)
{
  if (self)
    self->ref_cnt++;
  return self;
}

void
filterx_named_body_unref(FilterXNamedBody *self)
{
  if (!self || --self->ref_cnt > 0)
    return;

  g_assert(self->init_count == 0);
  filterx_scope_variable_layout_free(self->layout);
  g_free(self->committed_handles);
  filterx_expr_unref(self->block);
  g_free(self->name);
  g_free(self);
}

/* takes the reference of @block, also on failure */
gboolean
filterx_named_body_define(GlobalConfig *cfg, const gchar *name, FilterXExpr *block, GError **error)
{
  FilterXConfig *fxc = filterx_config_get(cfg);

  if (!_is_valid_name(name))
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "invalid name for a FilterX body, it may only contain letters, digits and underscores: %s", name);
      goto error;
    }

  if (filterx_function_exists(cfg, name))
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "a FilterX function with the same name already exists: %s", name);
      goto error;
    }

  if (g_hash_table_contains(fxc->named_bodies, name))
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "duplicate FilterX body definition: %s", name);
      goto error;
    }

  FilterXNamedBody *self = _named_body_new(name, block);
  g_hash_table_insert(fxc->named_bodies, self->name, self);
  return TRUE;

error:
  filterx_expr_unref(block);
  return FALSE;
}

FilterXNamedBody *
filterx_named_body_lookup(GlobalConfig *cfg, const gchar *name)
{
  if (!cfg)
    return NULL;

  FilterXConfig *fxc = filterx_config_get(cfg);
  return g_hash_table_lookup(fxc->named_bodies, name);
}

static void
_infer_body_types(FilterXNamedBody *self)
{
#if SYSLOG_NG_ENABLE_JIT
  FilterXTypeEnv *env = filterx_type_env_new();
  filterx_expr_infer_types(self->block, env);
  filterx_type_env_trace_dump(env, "end of body");
  filterx_type_env_free(env);
#endif
}

static void
_collect_committed_handles(FilterXNamedBody *self, GlobalConfig *cfg)
{
  g_free(self->committed_handles);
  self->committed_handles = g_new(FilterXVariableHandle, self->layout->num_variables);
  self->num_committed_handles = 0;

  for (guint32 i = 0; i < self->layout->num_variables; i++)
    {
      FilterXVariableHandle handle = self->layout->handles[i];

      if ((handle & FILTERX_HANDLE_FLOATING_BIT) && !filterx_config_is_variable_declared(cfg, handle))
        continue;
      self->committed_handles[self->num_committed_handles++] = handle;
    }
}

/* the body is compiled when it is first called, as if it was a block of
 * its own */
static gboolean
_named_body_init(FilterXNamedBody *self, GlobalConfig *cfg)
{
  if (self->init_count > 0)
    {
      self->init_count++;
      return TRUE;
    }

  if (self->initializing)
    {
      filterx_eval_push_error_info_printf("Failed to initialize FilterX body",
                                          "FilterX body %s calls itself", self->name);
      return FALSE;
    }

  /* the body is shared by every call, while the compile context is that of
   * the first caller: its continuation and pipe would make the expressions
   * of the body resume in that caller, whichever one they were called from.
   * The continuations of the body end at its top instead, a call continues
   * the caller, see FilterXEvalCall */
  FilterXEvalContext *compile_context = filterx_eval_get_context();
  const FilterXEvalContinuation *caller_continuation = NULL;
  FilterXExpr *caller_suspending_expr = NULL;
  LogPipe *caller_pipe = NULL;
  if (compile_context)
    {
      caller_continuation = compile_context->continuation;
      caller_pipe = compile_context->pipe;
      caller_suspending_expr = compile_context->suspending_expr;
      compile_context->continuation = NULL;
      compile_context->suspending_expr = NULL;
      compile_context->pipe = NULL;
    }

  self->initializing = TRUE;
  self->block = filterx_expr_optimize(self->block);
  gboolean success = filterx_expr_init(self->block, cfg);
  self->initializing = FALSE;

  if (compile_context)
    {
      self->suspending_expr = compile_context->suspending_expr;
      compile_context->continuation = caller_continuation;
      compile_context->suspending_expr = caller_suspending_expr;
      compile_context->pipe = caller_pipe;
    }

  if (!success)
    return FALSE;

  filterx_named_body_index_calls(self->block);
  _infer_body_types(self);
  filterx_scope_variable_layout_free(self->layout);
  self->layout = filterx_scope_variable_layout_new(self->block);
  self->layout->read_only = !filterx_expr_has_effect(self->block, FXE_WRITE);
  _collect_committed_handles(self, cfg);
  self->init_count = 1;
  return TRUE;
}

static void
_named_body_deinit(FilterXNamedBody *self, GlobalConfig *cfg)
{
  g_assert(self->init_count > 0);
  if (--self->init_count > 0)
    return;

  filterx_expr_deinit(self->block, cfg);
}

gboolean
filterx_named_body_init(FilterXNamedBody *self, GlobalConfig *cfg)
{
  return _named_body_init(self, cfg);
}

void
filterx_named_body_deinit(FilterXNamedBody *self, GlobalConfig *cfg)
{
  _named_body_deinit(self, cfg);
}

FilterXExpr *
filterx_named_body_get_block(FilterXNamedBody *self)
{
  g_assert(self->init_count > 0);
  return self->block;
}

FilterXScopeVariableLayout *
filterx_named_body_get_layout(FilterXNamedBody *self)
{
  g_assert(self->init_count > 0);
  return self->layout;
}

/* the call */

typedef struct _FilterXNamedBodyCall
{
  FilterXExpr super;
  FilterXNamedBody *body;
  /* where the caller continues after the call, see FilterXEvalCall */
  const FilterXEvalContinuation *continuation;
  /* among the calls to the same body in the block of the caller, see
   * filterx_named_body_index_calls() */
  guint index;
} FilterXNamedBodyCall;

FILTERX_EXPR_DEFINE_TYPE(named_body_call);

/* see FilterXEvalEndCallFunc */
static FilterXObject *
_end_call(FilterXExpr *s, FilterXEvalContext *context, FilterXAtomicFrame *frame, FilterXObject *result)
{
  /* done returns from the body */
  if (context->eval_control_modifier == FXC_DONE)
    context->eval_control_modifier = FXC_UNSET;

  if (result && filterx_object_truthy(result))
    {
      filterx_eval_commit_atomic(context, frame);
      filterx_object_unref(result);
      return filterx_boolean_new(TRUE);
    }

  /* a failing call, whose errors are those of the body */
  filterx_eval_discard_atomic(context, frame, FALSE);
  if (!result)
    return NULL;

  filterx_object_unref(result);
  return filterx_boolean_new(FALSE);
}

static FilterXObject *
_eval_call(FilterXExpr *s)
{
  FilterXNamedBodyCall *self = (FilterXNamedBodyCall *) s;
  FilterXNamedBody *body = self->body;
  FilterXEvalContext *context = filterx_eval_get_context();

  /* the caller of a resumed call evaluates the statement of the call
   * again, see FilterXEvalCall */
  FilterXObject *resumed_result = filterx_eval_take_resume_value();
  if (resumed_result)
    return resumed_result;

  FilterXAtomicFrame frame;
  gsize scope_size = filterx_eval_get_atomic_frame_size(context, body->layout);
  FilterXScope *scope = (FilterXScope *) g_alloca(scope_size);
  filterx_eval_begin_atomic(context, &frame, body->layout, scope, scope_size);

  FilterXEvalCall call =
  {
    .expr = s,
    .body_name = body->name,
    .index = self->index,
    .continuation = self->continuation,
    .end = _end_call,
    .outer = context->call,
  };
  context->call = &call;
  FilterXObject *result = filterx_expr_eval(body->block);
  context->call = call.outer;

  return _end_call(s, context, &frame, result);
}

static gboolean
_init_call(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXNamedBodyCall *self = (FilterXNamedBodyCall *) s;

  self->continuation = filterx_eval_get_continuation();

  if (!_named_body_init(self->body, cfg))
    return FALSE;

  if ((self->body->suspending_expr && !filterx_eval_register_suspending_expr(s, self->body->suspending_expr)) ||
      !filterx_expr_init_method(s, cfg))
    {
      _named_body_deinit(self->body, cfg);
      return FALSE;
    }
  return TRUE;
}

static void
_deinit_call(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXNamedBodyCall *self = (FilterXNamedBodyCall *) s;

  filterx_expr_deinit_method(s, cfg);
  _named_body_deinit(self->body, cfg);
}

/* the body is not a child: it is compiled on its own */
static gboolean
_call_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  return TRUE;
}

#if SYSLOG_NG_ENABLE_JIT

/* the body may have changed any of the variables it commits */
static void
_call_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXNamedBodyCall *self = (FilterXNamedBodyCall *) s;
  FilterXNamedBody *body = self->body;

  for (guint32 i = 0; i < body->num_committed_handles; i++)
    {
      FilterXAccessPath path;

      filterx_access_path_init(&path);
      path.root = body->committed_handles[i];
      filterx_type_env_clear_at_path(env, &path);
    }
  s->static_type = FILTERX_STATIC_TYPE_BOOLEAN;
}

#endif

static void
_free_call(FilterXExpr *s)
{
  FilterXNamedBodyCall *self = (FilterXNamedBodyCall *) s;

  filterx_named_body_unref(self->body);
  filterx_expr_free_method(s);
}

FilterXExpr *
filterx_named_body_call_new(FilterXNamedBody *body)
{
  FilterXNamedBodyCall *self = g_new0(FilterXNamedBodyCall, 1);

  filterx_expr_init_instance(&self->super, FILTERX_EXPR_TYPE_NAME(named_body_call), FXE_WRITE | FXE_WORLD);
  self->super.eval = _eval_call;
  self->super.init = _init_call;
  self->super.deinit = _deinit_call;
  self->super.walk_children = _call_walk;
  self->super.free_fn = _free_call;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _call_infer_types;
#endif
  self->super.name = body->name;
  self->body = filterx_named_body_ref(body);
  return &self->super;
}

gboolean
filterx_expr_is_named_body_call(FilterXExpr *expr)
{
  return expr && expr->type == FILTERX_EXPR_TYPE_NAME(named_body_call);
}

const FilterXVariableHandle *
filterx_named_body_call_get_committed_handles(FilterXExpr *s, guint32 *num_handles)
{
  FilterXNamedBodyCall *self = (FilterXNamedBodyCall *) s;

  g_assert(filterx_expr_is_named_body_call(s));
  *num_handles = self->body->num_committed_handles;
  return self->body->committed_handles;
}

static gboolean
_index_calls_in_child_exprs(FilterXExpr *parent, FilterXExpr **child, gpointer user_data)
{
  GHashTable **num_calls = (GHashTable **) user_data;
  FilterXExpr *expr = *child;

  if (filterx_expr_is_named_body_call(expr))
    {
      FilterXNamedBodyCall *call = (FilterXNamedBodyCall *) expr;

      if (!*num_calls)
        *num_calls = g_hash_table_new(g_direct_hash, g_direct_equal);
      call->index = GPOINTER_TO_UINT(g_hash_table_lookup(*num_calls, call->body));
      g_hash_table_insert(*num_calls, call->body, GUINT_TO_POINTER(call->index + 1));
    }

  return filterx_expr_walk_children(expr, _index_calls_in_child_exprs, user_data);
}

void
filterx_named_body_index_calls(FilterXExpr *block)
{
  GHashTable *num_calls = NULL;

  _index_calls_in_child_exprs(NULL, &block, &num_calls);
  if (num_calls)
    g_hash_table_unref(num_calls);
}

typedef struct _FindCallState
{
  const gchar *body_name;
  guint index;
  FilterXExpr *found;
} FindCallState;

static gboolean
_find_call_in_child_exprs(FilterXExpr *parent, FilterXExpr **child, gpointer user_data)
{
  FindCallState *state = (FindCallState *) user_data;
  FilterXExpr *expr = *child;

  if (filterx_expr_is_named_body_call(expr))
    {
      FilterXNamedBodyCall *call = (FilterXNamedBodyCall *) expr;

      if (call->index == state->index && strcmp(call->body->name, state->body_name) == 0)
        {
          state->found = expr;
          return FALSE;
        }
    }

  return filterx_expr_walk_children(expr, _find_call_in_child_exprs, user_data);
}

FilterXExpr *
filterx_named_body_find_call(FilterXExpr *block, const gchar *body_name, guint index)
{
  FindCallState state = { .body_name = body_name, .index = index };

  _find_call_in_child_exprs(NULL, &block, &state);
  return state.found;
}

FilterXNamedBody *
filterx_named_body_call_get_body(FilterXExpr *s)
{
  g_assert(filterx_expr_is_named_body_call(s));
  return ((FilterXNamedBodyCall *) s)->body;
}

const FilterXEvalContinuation *
filterx_named_body_call_get_continuation(FilterXExpr *s)
{
  g_assert(filterx_expr_is_named_body_call(s));
  return ((FilterXNamedBodyCall *) s)->continuation;
}
