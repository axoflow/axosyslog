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

#include "filterx/expr-atomic.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-primitive.h"

typedef struct _FilterXAtomic
{
  FilterXExpr super;
  FilterXExpr *body;
  /* that of the body, see _init_child() */
  FilterXEvalContinuation body_continuation;
} FilterXAtomic;

/* closes @frame by the @result (consumed) of the body */
static FilterXObject *
_end_frame(FilterXAtomic *self, FilterXEvalContext *context, FilterXAtomicFrame *frame, FilterXObject *result)
{
  gboolean success = result && filterx_object_truthy(result);
  filterx_object_unref(result);

  if (success)
    {
      filterx_eval_commit_atomic(context, frame);
    }
  else
    {
      msg_trace("FILTERX ATOMIC ROLLBACK",
                filterx_expr_format_location_tag(&self->super));
      filterx_eval_discard_atomic(context, frame, TRUE);
    }
  return filterx_boolean_new(success);
}

static FilterXObject *
_eval_atomic(FilterXExpr *s)
{
  FilterXAtomic *self = (FilterXAtomic *) s;
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXAtomicFrame frame;

  gsize scope_size = filterx_eval_get_atomic_frame_size(context, NULL);
  FilterXScope *scope = (FilterXScope *) g_alloca(scope_size);
  filterx_eval_begin_atomic(context, &frame, NULL, scope, scope_size);

  return _end_frame(self, context, &frame, filterx_expr_eval(self->body));
}

/* a resume in the body: the frame is the innermost one open in the
 * snapshot (see filterx_scope_dup()) */
static FilterXObject *
_continue_after_body(const FilterXEvalContinuation *continuation, FilterXObject *result)
{
  /* opened before the snapshot was taken, which has no errors: all of
   * them were pushed in the frame */
  FilterXAtomicFrame frame = { .error_count = 0 };

  return _end_frame((FilterXAtomic *) continuation->parent, filterx_eval_get_context(), &frame, result);
}

static gboolean
_init_child(FilterXExpr *s, FilterXExpr *child, GlobalConfig *cfg)
{
  FilterXAtomic *self = (FilterXAtomic *) s;

  return filterx_eval_init_child_with_continuation(s, child, cfg, &self->body_continuation, 0, _continue_after_body);
}

static gboolean
_atomic_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXAtomic *self = (FilterXAtomic *) s;

  return filterx_expr_visit(s, &self->body, f, user_data);
}

#if SYSLOG_NG_ENABLE_JIT

/* the body either takes effect as a whole, or not at all */
static void
_atomic_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXAtomic *self = (FilterXAtomic *) s;
  FilterXTypeEnv *body_env = filterx_type_env_clone(env);

  filterx_expr_infer_types(self->body, body_env);
  filterx_type_env_meet_into(env, body_env);
  filterx_type_env_free(body_env);

  s->static_type = FILTERX_STATIC_TYPE_BOOLEAN;
}

#endif

static void
_free(FilterXExpr *s)
{
  FilterXAtomic *self = (FilterXAtomic *) s;

  filterx_expr_unref(self->body);
  filterx_expr_free_method(s);
}

FILTERX_EXPR_DEFINE_TYPE(atomic);

FilterXExpr *
filterx_atomic_new(FilterXExpr *body)
{
  FilterXAtomic *self = g_new0(FilterXAtomic, 1);

  filterx_expr_init_instance(&self->super, FILTERX_EXPR_TYPE_NAME(atomic), FXE_READ);
  self->super.eval = _eval_atomic;
  self->super.walk_children = _atomic_walk;
  self->super.init_child = _init_child;
  self->super.free_fn = _free;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _atomic_infer_types;
#endif
  self->super.suppress_from_trace = TRUE;
  self->body = body;
  return &self->super;
}
