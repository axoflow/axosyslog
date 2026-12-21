/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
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

#include <criterion/criterion.h>
#include <criterion/new/assert.h>

#include "syslog-ng.h"
#include "apphook.h"
#include "cfg.h"
#include "scratch-buffers.h"
#include "logpipe.h"

#include "filterx/filterx-eval.h"
#include "filterx/filterx-config.h"
#include "filterx/filterx-pipe.h"
#include "filterx/expr-compound.h"
#include "filterx/expr-condition.h"
#include "filterx/expr-atomic.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-variable.h"
#include "filterx/expr-assign.h"
#include "filterx/expr-function.h"
#include "filterx/filterx-named-body.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "libtest/filterx-lib.h"
#include "libtest/grab-logging.h"

/*
 * Test expressions
 *
 * trace: appends its name to a global trace, so a test can tell which
 *        statements ran and in what order.  Returns a boolean of its
 *        choosing and optionally sets a control modifier (e.g. drop).
 *
 * suspend: what a real user of continuations (e.g. aggregate()) would do:
 *          copies the continuation it was initialized under, and on
 *          resume consumes the resume value and returns it.
 */

static GString *trace;

static void
_trace_append(const gchar *name)
{
  if (trace->len)
    g_string_append_c(trace, ',');
  g_string_append(trace, name);
}

static gboolean
_leaf_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  return TRUE;
}

typedef struct _TraceExpr
{
  FilterXExpr super;
  gchar *name;
  gboolean result;
  FilterXEvalControl control;
} TraceExpr;

static FilterXObject *
_trace_eval(FilterXExpr *s)
{
  TraceExpr *self = (TraceExpr *) s;

  _trace_append(self->name);
  if (self->control != FXC_UNSET)
    filterx_eval_set_control_modifier(filterx_eval_get_context(), self->control);
  return filterx_boolean_new(self->result);
}

static void
_trace_free(FilterXExpr *s)
{
  TraceExpr *self = (TraceExpr *) s;

  g_free(self->name);
  filterx_expr_free_method(s);
}

static FilterXExpr *
_trace_new_ext(const gchar *name, gboolean result, FilterXEvalControl control)
{
  TraceExpr *self = g_new0(TraceExpr, 1);

  filterx_expr_init_instance(&self->super, "test-trace", FXE_READ);
  self->super.eval = _trace_eval;
  self->super.walk_children = _leaf_walk;
  self->super.free_fn = _trace_free;
  self->name = g_strdup(name);
  self->result = result;
  self->control = control;
  return &self->super;
}

static FilterXExpr *
_trace_new(const gchar *name)
{
  return _trace_new_ext(name, TRUE, FXC_UNSET);
}

typedef struct _SuspendExpr
{
  FilterXExpr super;
  gchar *name;
  gboolean captured;
  FilterXEvalContinuation continuation;
  /* the pipe of the compile context it was initialized in */
  LogPipe *init_pipe;
  FilterXObject *resumed_with;
} SuspendExpr;

static gboolean
_suspend_init(FilterXExpr *s, GlobalConfig *cfg)
{
  SuspendExpr *self = (SuspendExpr *) s;

  /* borrowed and only valid during init: copy it */
  const FilterXEvalContinuation *continuation = filterx_eval_get_continuation();
  if (continuation)
    {
      self->continuation = *continuation;
      self->captured = TRUE;
    }
  if (!filterx_eval_register_suspending_expr(s, s))
    return FALSE;

  FilterXEvalContext *context = filterx_eval_get_context();
  self->init_pipe = context ? context->pipe : NULL;
  return filterx_expr_init_method(s, cfg);
}

/* @resume_value is consumed */
static FilterXObject *
_suspend_eval_with(FilterXExpr *s, FilterXObject *resume_value)
{
  SuspendExpr *self = (SuspendExpr *) s;

  _trace_append(self->name);
  filterx_object_unref(self->resumed_with);
  self->resumed_with = filterx_object_ref(resume_value);
  return resume_value;
}

static FilterXObject *
_suspend_eval(FilterXExpr *s)
{
  FilterXObject *resume_value = filterx_eval_take_resume_value();
  if (resume_value)
    return _suspend_eval_with(s, resume_value);

  _trace_append(((SuspendExpr *) s)->name);
  return filterx_boolean_new(TRUE);
}

static void
_suspend_free(FilterXExpr *s)
{
  SuspendExpr *self = (SuspendExpr *) s;

  filterx_object_unref(self->resumed_with);
  g_free(self->name);
  filterx_expr_free_method(s);
}

/* a parent like an if or a switch for the block in it */
static FilterXExpr *
_block_parent_new(FilterXExpr *block)
{
  FilterXExpr *self = filterx_expr_wrapper_new(block);

  self->init_child = filterx_eval_init_tail_child;
  return self;
}

/* a parent like an assignment for its right hand side */
static FilterXExpr *
_assign_like_new(FilterXExpr *rhs)
{
  FilterXExpr *self = filterx_expr_wrapper_new(rhs);

  self->init_child = filterx_eval_init_first_child;
  return self;
}

static FilterXExpr *
_suspend_new(const gchar *name)
{
  SuspendExpr *self = g_new0(SuspendExpr, 1);

  filterx_expr_init_instance(&self->super, "test-suspend", FXE_READ);
  self->super.init = _suspend_init;
  self->super.eval = _suspend_eval;
  self->super.walk_children = _leaf_walk;
  self->super.free_fn = _suspend_free;
  self->name = g_strdup(name);
  return &self->super;
}

static SuspendExpr *
_as_suspend(FilterXExpr *expr)
{
  return (SuspendExpr *) expr;
}

static void
_free_expr(FilterXExpr *expr)
{
  filterx_expr_deinit(expr, configuration);
  filterx_expr_unref(expr);
}

/* resume @continuation in a fresh eval context of its own, the way the
 * framework would do it on a dup of the original context */
static FilterXEvalResult
_resume_in_new_context(const FilterXEvalContinuation *continuation, FilterXObject *resume_value)
{
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;
  FilterXEvalResult result = FXE_FAILURE;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, NULL)
  {
    result = filterx_eval_resume_continuation(&eval_context, continuation, resume_value);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  log_msg_unref(msg);
  return result;
}

static FilterXEvalResult
_resume_suspend_in_new_context(FilterXExpr *suspend)
{
  FilterXObject *resume_value = filterx_boolean_new(TRUE);
  FilterXEvalResult result = _resume_in_new_context(&_as_suspend(suspend)->continuation, resume_value);
  filterx_object_unref(resume_value);
  return result;
}

static FilterXExpr *
_break_target(FilterXExpr *compound)
{
  filterx_compound_expr_set_break_target(compound);
  return compound;
}

/*
 * Capturing the continuation at init time
 */

Test(filterx_continuation, test_each_statement_of_a_compound_gets_its_own_continuation)
{
  FilterXExpr *s0 = _suspend_new("s0");
  FilterXExpr *s1 = _suspend_new("s1");
  FilterXExpr *s2 = _suspend_new("s2");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, s0, s1, s2, NULL);

  cr_assert(filterx_expr_init(block, configuration));

  FilterXExpr *statements[] = { s0, s1, s2 };
  for (gsize i = 0; i < G_N_ELEMENTS(statements); i++)
    {
      SuspendExpr *s = _as_suspend(statements[i]);
      cr_assert(s->captured, "statement %" G_GSIZE_FORMAT " captured no continuation", i);
      cr_assert_eq(s->continuation.parent, block);
      cr_assert_eq(s->continuation.statement_expr, statements[i]);
      cr_assert_eq(s->continuation.statement_index, i);
      cr_assert_null(s->continuation.outer);
    }

  _free_expr(block);
}

Test(filterx_continuation, test_non_compound_parent_inherits_the_enclosing_statement)
{
  /* the suspend point is buried in an expression: resuming re-runs the
   * whole statement, not just the suspend point */
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *statement = _assign_like_new(_assign_like_new(suspend));
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, _trace_new("a"), statement, NULL);

  cr_assert(filterx_expr_init(block, configuration));

  SuspendExpr *s = _as_suspend(suspend);
  cr_assert(s->captured);
  cr_assert_eq(s->continuation.parent, block);
  cr_assert_eq(s->continuation.statement_expr, statement);
  cr_assert_eq(s->continuation.statement_index, 1);

  _free_expr(block);
}

Test(filterx_continuation, test_nested_compound_links_to_the_enclosing_statement)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *inner = filterx_compound_expr_new_va(FALSE, _trace_new("b"), suspend, NULL);
  FilterXExpr *if_like = _block_parent_new(inner);
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, _trace_new("a"), if_like, _trace_new("c"), NULL);

  cr_assert(filterx_expr_init(outer, configuration));

  const FilterXEvalContinuation *c = &_as_suspend(suspend)->continuation;
  cr_assert_eq(c->parent, inner);
  cr_assert_eq(c->statement_expr, suspend);
  cr_assert_eq(c->statement_index, 1);

  /* the statement of the outer block the inner one is nested in */
  cr_assert_not_null(c->outer);
  cr_assert_eq(c->outer->parent, outer);
  cr_assert_eq(c->outer->statement_expr, if_like);
  cr_assert_eq(c->outer->statement_index, 1);
  cr_assert_null(c->outer->outer);

  _free_expr(outer);
}

Test(filterx_continuation, test_continuations_outlive_init_and_compile_continuation_is_restored)
{
  FilterXEvalContext *compile_context = filterx_eval_get_context();
  const FilterXEvalContinuation top = { 0 };
  compile_context->continuation = &top;

  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *inner = filterx_compound_expr_new_va(FALSE, suspend, NULL);
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, inner, NULL);

  compile_context->tail_expr = outer;
  cr_assert(filterx_expr_init(outer, configuration));
  cr_assert_eq(compile_context->continuation, &top);
  cr_assert_eq(compile_context->tail_expr, outer);
  compile_context->continuation = NULL;
  compile_context->tail_expr = NULL;

  /* the chain is owned by the compounds, not by the stack of init: it
   * still reads the same after init returned */
  const FilterXEvalContinuation *c = &_as_suspend(suspend)->continuation;
  cr_assert_eq(c->outer->parent, outer);
  cr_assert_eq(c->outer->outer, &top);
  cr_assert_eq(c->outer->outer->outer, NULL);

  _free_expr(outer);
}

/* a named body is shared by all of its users: the continuations of its
 * expressions end at its top, and it has no pipe, whichever caller
 * initialized it */
Test(filterx_continuation, test_continuations_of_a_named_body_end_at_its_top)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *body = filterx_compound_expr_new_va(FALSE, _trace_new("b"), suspend, NULL);
  GError *error = NULL;
  cr_assert(filterx_named_body_define(configuration, "body", body, &error), "%s", error ? error->message : "");

  FilterXExpr *call = filterx_function_lookup(configuration, "body", NULL, &error);
  cr_assert_not_null(call, "%s", error ? error->message : "");
  FilterXExpr *caller = filterx_compound_expr_new_va(FALSE, _trace_new("a"), call, NULL);

  FilterXEvalContext *compile_context = filterx_eval_get_context();
  const FilterXEvalContinuation top = { 0 };
  LogPipe *caller_pipe = log_pipe_new(configuration);
  compile_context->continuation = &top;
  compile_context->pipe = caller_pipe;
  compile_context->tail_expr = caller;

  cr_assert(filterx_expr_init(caller, configuration));

  /* the compile context of the caller is restored */
  cr_assert_eq(compile_context->continuation, &top);
  cr_assert_eq(compile_context->pipe, caller_pipe);
  compile_context->continuation = NULL;
  compile_context->pipe = NULL;
  compile_context->tail_expr = NULL;

  SuspendExpr *s = _as_suspend(suspend);
  cr_assert(s->captured);
  cr_assert_eq(s->continuation.parent, body);
  cr_assert_eq(s->continuation.statement_index, 1);
  cr_assert_null(s->continuation.outer);
  cr_assert_null(s->init_pipe);

  _free_expr(caller);
  log_pipe_unref(caller_pipe);
}

Test(filterx_continuation, test_compound_can_be_initialized_without_an_eval_context)
{
  FilterXEvalContext *outer_context = filterx_eval_get_context();

  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, NULL);

  filterx_eval_set_context(NULL);
  gboolean ok = filterx_expr_init(block, configuration);
  filterx_eval_set_context(outer_context);

  cr_assert(ok);
  cr_assert_not(_as_suspend(suspend)->captured);

  _free_expr(block);
}

/*
 * Resuming
 */

Test(filterx_continuation, test_resume_starts_at_the_suspended_statement)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, _trace_new("a"), suspend, _trace_new("b"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  FilterXObject *resume_value = filterx_string_new("resumed", -1);

  cr_assert_eq(_resume_in_new_context(&_as_suspend(suspend)->continuation, resume_value), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,b");
  assert_object_str_equals(_as_suspend(suspend)->resumed_with, "resumed");

  filterx_object_unref(resume_value);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_in_nested_compound_continues_the_enclosing_block)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *inner = filterx_compound_expr_new_va(FALSE, _trace_new("a"), suspend, _trace_new("b"), NULL);
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, _trace_new("pre"), _block_parent_new(inner),
                                                    _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(outer, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,b,c");

  _free_expr(outer);
}

Test(filterx_continuation, test_resume_continues_through_several_levels)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *l2 = filterx_compound_expr_new_va(FALSE, suspend, _trace_new("l2"), NULL);
  FilterXExpr *l1 = filterx_compound_expr_new_va(FALSE, l2, _trace_new("l1"), NULL);
  FilterXExpr *l0 = filterx_compound_expr_new_va(FALSE, l1, _trace_new("l0"), NULL);
  cr_assert(filterx_expr_init(l0, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,l2,l1,l0");

  _free_expr(l0);
}

Test(filterx_continuation, test_drop_in_nested_compound_ends_the_whole_block)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *inner = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("drop", TRUE, FXC_DROP),
                                                    _trace_new("b"), NULL);
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, inner, _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(outer, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_DROP);
  cr_assert_str_eq(trace->str, "s,drop");

  _free_expr(outer);
}

Test(filterx_continuation, test_failure_in_nested_compound_fails_the_whole_block)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *inner = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("falsy", FALSE, FXC_UNSET),
                                                    _trace_new("b"), NULL);
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, inner, _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(outer, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_FAILURE);
  cr_assert_str_eq(trace->str, "s,falsy");

  _free_expr(outer);
}

Test(filterx_continuation, test_break_ends_the_switch_body_and_continues_after_it)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *body = _break_target(filterx_compound_expr_new_va(FALSE, suspend,
                                                                 _trace_new_ext("break", TRUE, FXC_BREAK),
                                                                 _trace_new("after-break"), NULL));
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, _block_parent_new(body), _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(outer, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,break,c");

  _free_expr(outer);
}

Test(filterx_continuation, test_break_in_a_block_nested_in_a_switch_body_ends_the_switch)
{
  /* switch (...) { case ...: if (...) { s; break; y; } z; } c; */
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *if_body = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("break", TRUE, FXC_BREAK),
                                                      _trace_new("y"), NULL);
  FilterXExpr *switch_body = _break_target(filterx_compound_expr_new_va(FALSE, _block_parent_new(if_body),
                                           _trace_new("z"), NULL));
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, _block_parent_new(switch_body), _trace_new("c"),
                                                    NULL);
  cr_assert(filterx_expr_init(outer, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,break,c");

  _free_expr(outer);
}

Test(filterx_continuation, test_resume_value_is_one_shot)
{
  /* two suspend points after one another: only the first one, the one
   * we resume, may see the value */
  FilterXExpr *s0 = _suspend_new("s0");
  FilterXExpr *s1 = _suspend_new("s1");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, s0, s1, NULL);
  cr_assert(filterx_expr_init(block, configuration));

  FilterXObject *resume_value = filterx_string_new("resumed", -1);

  cr_assert_eq(_resume_in_new_context(&_as_suspend(s0)->continuation, resume_value), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s0,s1");
  cr_assert_not_null(_as_suspend(s0)->resumed_with);
  cr_assert_null(_as_suspend(s1)->resumed_with);
  cr_assert_null(filterx_eval_take_resume_value());

  filterx_object_unref(resume_value);
  _free_expr(block);
}

/* if (@condition) { t; } else { f; } */
static FilterXExpr *
_if_else_new(FilterXExpr *condition)
{
  FilterXExpr *conditional = filterx_conditional_new(condition);

  filterx_conditional_set_true_branch(conditional, filterx_compound_expr_new_va(FALSE, _trace_new("t"), NULL));
  filterx_conditional_set_false_branch(conditional, filterx_compound_expr_new_va(FALSE, _trace_new("f"), NULL));
  return conditional;
}

static FilterXEvalResult
_resume_suspend_with(FilterXExpr *suspend, gboolean value)
{
  FilterXObject *resume_value = filterx_boolean_new(value);
  FilterXEvalResult result = _resume_in_new_context(&_as_suspend(suspend)->continuation, resume_value);
  filterx_object_unref(resume_value);
  return result;
}

Test(filterx_continuation, test_condition_has_a_continuation_of_its_own)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *conditional = _if_else_new(suspend);
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, _trace_new("a"), conditional, NULL);

  cr_assert(filterx_expr_init(block, configuration));

  const FilterXEvalContinuation *c = &_as_suspend(suspend)->continuation;
  cr_assert_eq(c->parent, conditional);
  cr_assert_eq(c->statement_expr, suspend);
  cr_assert_not_null(c->continue_after);
  cr_assert_eq(c->outer->parent, block);
  cr_assert_eq(c->outer->statement_index, 1);

  _free_expr(block);
}

Test(filterx_continuation, test_branches_of_a_conditional_continue_the_enclosing_statement)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *conditional = filterx_conditional_new(_trace_new("cond"));
  filterx_conditional_set_true_branch(conditional, filterx_compound_expr_new_va(FALSE, suspend, NULL));
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, conditional, _trace_new("c"), NULL);

  cr_assert(filterx_expr_init(block, configuration));

  const FilterXEvalContinuation *c = &_as_suspend(suspend)->continuation;
  cr_assert(filterx_expr_is_compound(c->parent));
  cr_assert_eq(c->outer->parent, block);

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,c");

  _free_expr(block);
}

Test(filterx_continuation, test_resume_in_the_condition_picks_the_branch)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, _if_else_new(suspend), _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  cr_assert_eq(_resume_suspend_with(suspend, TRUE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,t,c");

  g_string_truncate(trace, 0);
  cr_assert_eq(_resume_suspend_with(suspend, FALSE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,f,c");

  _free_expr(block);
}

/* the shape of "if atomic { ... } else { ... }": the condition is a block */
Test(filterx_continuation, test_resume_in_a_block_in_the_condition_picks_the_branch)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *condition = filterx_compound_expr_new_va(FALSE, suspend, _trace_new("after-s"), NULL);
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, _if_else_new(condition), _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  const FilterXEvalContinuation *c = &_as_suspend(suspend)->continuation;
  cr_assert_eq(c->parent, condition);
  cr_assert_eq(c->outer->statement_expr, condition);

  cr_assert_eq(_resume_suspend_with(suspend, TRUE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s,after-s,t,c");

  /* a falsy statement fails the block of the condition and so the
   * conditional, as without a resume (an atomic turns it into false) */
  g_string_truncate(trace, 0);
  cr_assert_eq(_resume_suspend_with(suspend, FALSE), FXE_FAILURE);
  cr_assert_str_eq(trace->str, "s");

  _free_expr(block);
}

Test(filterx_continuation, test_unconsumed_resume_value_is_released)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, _trace_new("a"), suspend, _trace_new("b"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  /* resume past the suspend point: nobody takes the value */
  FilterXEvalContinuation continuation = _as_suspend(suspend)->continuation;
  continuation.statement_index = 2;
  continuation.statement_expr = NULL;

  FilterXObject *resume_value = filterx_string_new("resumed", -1);
  guint32 ref_cnt_before = resume_value->ref_cnt;

  cr_assert_eq(_resume_in_new_context(&continuation, resume_value), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "b");
  cr_assert_eq(resume_value->ref_cnt, ref_cnt_before);

  filterx_object_unref(resume_value);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_without_parent_runs_the_statement_alone)
{
  FilterXExpr *suspend = _suspend_new("s");
  cr_assert(filterx_expr_init(suspend, configuration));

  FilterXEvalContinuation continuation = { .statement_expr = suspend };
  FilterXObject *resume_value = filterx_boolean_new(TRUE);

  cr_assert_eq(_resume_in_new_context(&continuation, resume_value), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "s");
  cr_assert_not_null(_as_suspend(suspend)->resumed_with);

  filterx_object_unref(resume_value);
  _free_expr(suspend);
}

Test(filterx_continuation, test_falsy_resume_value_fails_the_resumed_block)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, _trace_new("b"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  FilterXObject *resume_value = filterx_boolean_new(FALSE);

  cr_assert_eq(_resume_in_new_context(&_as_suspend(suspend)->continuation, resume_value), FXE_FAILURE);
  cr_assert_str_eq(trace->str, "s");

  filterx_object_unref(resume_value);
  _free_expr(block);
}

Test(filterx_continuation, test_failing_statement_after_resume_point_fails)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("falsy", FALSE, FXC_UNSET),
                                                    _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_FAILURE);
  cr_assert_str_eq(trace->str, "s,falsy");

  _free_expr(block);
}

Test(filterx_continuation, test_drop_after_resume_point_drops)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("drop", TRUE, FXC_DROP),
                                                    _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  cr_assert_eq(_resume_suspend_in_new_context(suspend), FXE_DROP);
  cr_assert_str_eq(trace->str, "s,drop");

  _free_expr(block);
}

/* a resume ends like filterx_eval_exec() does, and does not start with
 * what a previous evaluation of the same context left behind */
Test(filterx_continuation, test_resume_cleans_up_like_exec)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("falsy", FALSE, FXC_UNSET),
                                                    NULL);
  cr_assert(filterx_expr_init(block, configuration));

  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, NULL)
  {
    filterx_eval_enable_failure_info(&eval_context, TRUE);
    /* left over by an earlier evaluation */
    eval_context.eval_control_modifier = FXC_DROP;

    cr_assert_eq(filterx_eval_resume_continuation(&eval_context, &_as_suspend(suspend)->continuation, NULL),
                 FXE_FAILURE);
    cr_assert_str_eq(trace->str, "s,falsy");
    cr_assert_eq(eval_context.error_count, 0);
    cr_assert_eq(filterx_eval_get_failure_info(&eval_context)->len, 1);
    cr_assert(filterx_scope_is_dirty(eval_context.scope));
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  log_msg_unref(msg);
  _free_expr(block);
}

/*
 * Resuming on a snapshot of the original context
 */

typedef struct _VarProbeExpr
{
  FilterXExpr super;
  FilterXVariableHandle handle;
  FilterXObject *seen;
} VarProbeExpr;

static FilterXObject *
_var_probe_eval(FilterXExpr *s)
{
  VarProbeExpr *self = (VarProbeExpr *) s;

  _trace_append("probe");
  FilterXVariable *v = filterx_scope_lookup_variable(filterx_eval_get_scope(), self->handle, 0);
  if (v)
    {
      filterx_object_unref(self->seen);
      self->seen = filterx_variable_get_value(v);
    }
  return filterx_boolean_new(TRUE);
}

static void
_var_probe_free(FilterXExpr *s)
{
  VarProbeExpr *self = (VarProbeExpr *) s;

  filterx_object_unref(self->seen);
  filterx_expr_free_method(s);
}

static FilterXExpr *
_var_probe_new(FilterXVariableHandle handle)
{
  VarProbeExpr *self = g_new0(VarProbeExpr, 1);

  filterx_expr_init_instance(&self->super, "test-var-probe", FXE_READ);
  self->super.eval = _var_probe_eval;
  self->super.walk_children = _leaf_walk;
  self->super.free_fn = _var_probe_free;
  self->handle = handle;
  return &self->super;
}

Test(filterx_continuation, test_resume_on_snapshot_sees_state_from_before_the_suspension)
{
  FilterXVariableHandle handles[] = { filterx_map_varname_to_handle("before", FX_VAR_DECLARED_FLOATING) };
  FilterXScopeVariableLayout *layout = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *probe = _var_probe_new(handles[0]);
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, probe, NULL);
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *outer_context = filterx_eval_get_context();
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;
  FilterXEvalContext *snapshot = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, layout)
  {
    FilterXVariable *v = filterx_scope_register_variable(eval_context.scope, FX_VAR_DECLARED_FLOATING, handles[0], 0);
    FilterXObject *o = filterx_string_new("set-before-suspend", -1);
    filterx_scope_set_variable(eval_context.scope, v, &o, TRUE);
    filterx_object_unref(o);

    snapshot = filterx_eval_context_dup(&eval_context, filterx_config_get(configuration)->global_env);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  /* the original evaluation is completely gone by now */
  log_msg_unref(msg);

  filterx_eval_set_context(snapshot);
  FilterXObject *resume_value = filterx_boolean_new(TRUE);
  cr_assert_eq(filterx_eval_resume_continuation(snapshot, &_as_suspend(suspend)->continuation, resume_value),
               FXE_SUCCESS);
  filterx_object_unref(resume_value);
  filterx_eval_set_context(outer_context);

  cr_assert_str_eq(trace->str, "s,probe");
  VarProbeExpr *p = (VarProbeExpr *) probe;
  cr_assert_not_null(p->seen);
  assert_object_str_equals(p->seen, "set-before-suspend");

  /* release what came from the snapshot's arena before the snapshot */
  filterx_object_unref(p->seen);
  p->seen = NULL;
  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(layout);
  _free_expr(block);
}

/*
 * log_filterx_pipe_resume_and_forward()
 */

typedef struct _CapturePipe
{
  LogPipe super;
  gint count;
  FilterXEvalContext *seen_context;
  gboolean seen_fork_point;
  LogMessage *last_msg;
} CapturePipe;

static void
_capture_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  CapturePipe *self = (CapturePipe *) s;

  self->count++;
  self->seen_context = path_options->filterx_context;
  self->seen_fork_point = filterx_scope_is_fork_point(path_options->filterx_context->scope);
  /* while the message is forwarded, the snapshot is still the active context */
  cr_assert_eq(filterx_eval_get_context(), path_options->filterx_context);
  log_msg_unref(self->last_msg);
  self->last_msg = log_msg_ref(msg);
  log_msg_drop(msg, path_options, AT_PROCESSED);
}

/* a filterx pipe of @block (taken over) followed by @capture */
static LogPipe *
_new_filterx_pipe_with_block_into(FilterXExpr *block, CapturePipe *capture)
{
  LogPipe *pipe = log_filterx_pipe_new(block, configuration);
  cr_assert(log_pipe_init(pipe));

  log_pipe_init_instance(&capture->super, configuration);
  capture->super.queue = _capture_queue;
  capture->super.flags |= PIF_INITIALIZED;
  log_pipe_append(pipe, &capture->super);
  return pipe;
}

/* a filterx pipe (whose own block is irrelevant here) followed by @capture */
static LogPipe *
_new_filterx_pipe_into(CapturePipe *capture)
{
  return _new_filterx_pipe_with_block_into(filterx_literal_new(filterx_boolean_new(TRUE)), capture);
}

static void
_free_filterx_pipe(LogPipe *pipe, CapturePipe *capture)
{
  log_msg_unref(capture->last_msg);
  log_pipe_deinit(pipe);
  log_pipe_unref(pipe);
}

/* snapshot an evaluation of a fresh message that went through @pipe */
static FilterXEvalContext *
_snapshot_in_pipe(LogPipe *pipe)
{
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;
  FilterXEvalContext *snapshot = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, NULL)
  {
    eval_context.pipe = pipe;
    snapshot = filterx_eval_context_dup(&eval_context, filterx_config_get(configuration)->global_env);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);
  log_msg_unref(msg);
  return snapshot;
}

/* resume in @configuration, returns whether it was resumed */
static gboolean
_resume_and_forward(FilterXEvalContext *snapshot, FilterXExpr *suspend)
{
  FilterXEvalContext *outer_context = filterx_eval_get_context();
  FilterXObject *resume_value = filterx_boolean_new(TRUE);

  /* resuming happens from an async event, outside of any evaluation */
  filterx_eval_set_context(NULL);
  gboolean resumed = log_filterx_pipe_resume_and_forward(snapshot, configuration,
                                                         &_as_suspend(suspend)->continuation, resume_value);
  cr_assert_null(filterx_eval_get_context());
  cr_assert_null(snapshot->path_options);
  filterx_eval_set_context(outer_context);

  filterx_object_unref(resume_value);
  return resumed;
}

Test(filterx_continuation, test_resume_and_forward_forwards_on_success)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, _trace_new("a"), suspend, _trace_new("b"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  CapturePipe capture = { 0 };
  LogPipe *pipe = _new_filterx_pipe_into(&capture);
  FilterXEvalContext *snapshot = _snapshot_in_pipe(pipe);

  _resume_and_forward(snapshot, suspend);

  cr_assert_str_eq(trace->str, "s,b");
  cr_assert_eq(capture.count, 1);
  cr_assert_eq(capture.seen_context, snapshot);
  /* evaluations downstream must not move the snapshot's variables or leave
   * their allocations in its arena */
  cr_assert(capture.seen_fork_point);

  filterx_eval_context_free_dup(snapshot);
  _free_filterx_pipe(pipe, &capture);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_and_forward_goes_to_the_pipe_the_message_went_through)
{
  /* the same block, shared by two pipes, as log_filterx_pipe_clone() does */
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, NULL);
  cr_assert(filterx_expr_init(block, configuration));

  CapturePipe capture1 = { 0 }, capture2 = { 0 };
  LogPipe *pipe1 = _new_filterx_pipe_into(&capture1);
  LogPipe *pipe2 = _new_filterx_pipe_into(&capture2);
  FilterXEvalContext *snapshot = _snapshot_in_pipe(pipe2);
  FilterXScope *snapshot_scope = snapshot->scope;

  /* the block was initialized by pipe1, but the message went through pipe2 */
  cr_assert(_resume_and_forward(snapshot, suspend));

  cr_assert_eq(capture1.count, 0);
  cr_assert_eq(capture2.count, 1);
  /* no reload: the snapshot is resumed as it is */
  cr_assert_eq(snapshot->pipe, pipe2);
  cr_assert_eq(snapshot->scope, snapshot_scope);

  filterx_eval_context_free_dup(snapshot);
  _free_filterx_pipe(pipe1, &capture1);
  _free_filterx_pipe(pipe2, &capture2);
  _free_expr(block);
}

static FilterXObject *
_write_msg_eval(FilterXExpr *s)
{
  LogMessage *msg = filterx_eval_make_message_writable(filterx_eval_get_context());
  log_msg_set_value(msg, LM_V_MESSAGE, "written", -1);
  return filterx_boolean_new(TRUE);
}

static FilterXExpr *
_write_msg_new(void)
{
  FilterXExpr *self = g_new0(FilterXExpr, 1);

  filterx_expr_init_instance(self, "test-write-msg", FXE_WRITE);
  self->eval = _write_msg_eval;
  self->walk_children = _leaf_walk;
  return self;
}

Test(filterx_continuation, test_resumed_block_can_write_a_write_protected_message)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, _write_msg_new(), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  CapturePipe capture = { 0 };
  LogPipe *pipe = _new_filterx_pipe_into(&capture);
  FilterXEvalContext *snapshot = _snapshot_in_pipe(pipe);

  /* e.g. the message was forked after the snapshot was taken */
  LogMessage *original = log_msg_ref(snapshot->msg);
  log_msg_write_protect(original);

  _resume_and_forward(snapshot, suspend);

  cr_assert_eq(capture.count, 1);
  cr_assert_neq(capture.last_msg, original);
  cr_assert_str_eq(log_msg_get_value(capture.last_msg, LM_V_MESSAGE, NULL), "written");

  log_msg_unref(original);
  filterx_eval_context_free_dup(snapshot);
  _free_filterx_pipe(pipe, &capture);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_and_forward_does_not_forward_a_dropped_message)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("drop", TRUE, FXC_DROP), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  CapturePipe capture = { 0 };
  LogPipe *pipe = _new_filterx_pipe_into(&capture);
  FilterXEvalContext *snapshot = _snapshot_in_pipe(pipe);

  _resume_and_forward(snapshot, suspend);

  cr_assert_str_eq(trace->str, "s,drop");
  cr_assert_eq(capture.count, 0);

  filterx_eval_context_free_dup(snapshot);
  _free_filterx_pipe(pipe, &capture);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_and_forward_does_not_forward_a_failed_message)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, _trace_new_ext("falsy", FALSE, FXC_UNSET), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  CapturePipe capture = { 0 };
  LogPipe *pipe = _new_filterx_pipe_into(&capture);
  FilterXEvalContext *snapshot = _snapshot_in_pipe(pipe);

  _resume_and_forward(snapshot, suspend);

  cr_assert_str_eq(trace->str, "s,falsy");
  cr_assert_eq(capture.count, 0);

  filterx_eval_context_free_dup(snapshot);
  _free_filterx_pipe(pipe, &capture);
  _free_expr(block);
}

/* evaluates @child and keeps the result */
typedef struct _KeepExpr
{
  FilterXExpr super;
  FilterXExpr *child;
  FilterXObject *kept;
} KeepExpr;

static FilterXObject *
_keep_eval(FilterXExpr *s)
{
  KeepExpr *self = (KeepExpr *) s;

  FilterXObject *result = filterx_expr_eval(self->child);
  if (!result)
    return NULL;
  filterx_object_unref(self->kept);
  self->kept = filterx_object_copy(result);
  filterx_object_unref(result);
  return filterx_boolean_new(TRUE);
}

static gboolean
_keep_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  KeepExpr *self = (KeepExpr *) s;

  return filterx_expr_visit(s, &self->child, f, user_data);
}

static void
_keep_free(FilterXExpr *s)
{
  KeepExpr *self = (KeepExpr *) s;

  filterx_object_unref(self->kept);
  filterx_expr_unref(self->child);
  filterx_expr_free_method(s);
}

static FilterXExpr *
_keep_new(FilterXExpr *child)
{
  KeepExpr *self = g_new0(KeepExpr, 1);

  filterx_expr_init_instance(&self->super, "test-keep", FXE_READ);
  self->super.eval = _keep_eval;
  self->super.walk_children = _keep_walk;
  self->super.free_fn = _keep_free;
  self->child = child;
  return &self->super;
}

/* snapshot an evaluation in @pipe, where a block laid out as @layout set
 * the variable of @handle to @value */
static FilterXEvalContext *
_snapshot_in_pipe_with_variable(LogPipe *pipe, FilterXScopeVariableLayout *layout, FilterXVariableHandle handle,
                                const gchar *value)
{
  FilterXEvalContext *outer_context = filterx_eval_get_context();
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;
  FilterXEvalContext *snapshot = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, layout)
  {
    eval_context.pipe = pipe;
    gint idx = filterx_scope_variable_layout_get_index(layout, handle);
    FilterXVariable *v = filterx_scope_register_variable(eval_context.scope, FX_VAR_FLOATING, handle, idx);
    FilterXObject *o = filterx_string_new(value, -1);
    filterx_scope_set_variable(eval_context.scope, v, &o, TRUE);
    filterx_object_unref(o);

    snapshot = filterx_eval_context_dup(&eval_context, filterx_config_get(configuration)->global_env);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);
  filterx_eval_set_context(outer_context);
  log_msg_unref(msg);
  return snapshot;
}

static void
_place_instance(LogPipe *pipe, const gchar *expr_path)
{
  g_free(pipe->expr_path);
  pipe->expr_path = g_strdup(expr_path);
  pipe->flags |= PIF_CLONED;
  g_ptr_array_add(configuration->tree.initialized_pipes, log_pipe_ref(pipe));
}

static void
_unplace_instance(LogPipe *pipe)
{
  cr_assert(g_ptr_array_remove(configuration->tree.initialized_pipes, pipe));
  log_pipe_unref(pipe);
}

Test(filterx_continuation, test_resume_after_a_reload_continues_in_the_pipe_at_the_same_place_under_its_layout)
{
  /* registered first, so it sorts before "reload_local" in a layout: the
   * new compilation of the block puts "reload_local" in another slot */
  FilterXVariableHandle added = filterx_map_varname_to_handle("reload_added", FX_VAR_FLOATING);
  FilterXVariableHandle local = filterx_map_varname_to_handle("reload_local", FX_VAR_FLOATING);
  cr_assert_lt(added, local);

  /* the old configuration: its block only had "reload_local" */
  CapturePipe old_capture = { 0 };
  LogPipe *old_pipe = _new_filterx_pipe_into(&old_capture);
  old_pipe->expr_path = g_strdup("source(s1)>log");
  FilterXScopeVariableLayout *old_layout = filterx_scope_variable_layout_new_from_handles(&local, 1);
  FilterXEvalContext *snapshot = _snapshot_in_pipe_with_variable(old_pipe, old_layout, local, "set-before-suspend");
  filterx_scope_variable_layout_free(old_layout);

  /* the reload tears the old configuration down */
  log_pipe_deinit(old_pipe);

  /* the new one adds a statement before the suspension point */
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *keep = _keep_new(filterx_floating_variable_expr_new("reload_local"));
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, filterx_floating_variable_expr_new("reload_added"),
                                                    suspend, keep, NULL);
  CapturePipe new_capture = { 0 };
  LogPipe *new_pipe = _new_filterx_pipe_with_block_into(block, &new_capture);
  _place_instance(new_pipe, "source(s1)>log");

  _resume_and_forward(snapshot, suspend);

  cr_assert_eq(old_capture.count, 0);
  cr_assert_eq(new_capture.count, 1);
  cr_assert_eq(snapshot->pipe, new_pipe);
  KeepExpr *k = (KeepExpr *) keep;
  cr_assert_not_null(k->kept);
  assert_object_str_equals(k->kept, "set-before-suspend");

  filterx_object_unref(k->kept);
  k->kept = NULL;
  filterx_eval_context_free_dup(snapshot);
  _unplace_instance(new_pipe);
  _free_filterx_pipe(new_pipe, &new_capture);
  log_msg_unref(old_capture.last_msg);
  log_pipe_unref(old_pipe);
}

/* another instance of the block of @pipe, as cfg-tree does it for a block
 * referenced more than once, followed by @capture */
static LogPipe *
_clone_filterx_pipe_into(LogPipe *pipe, CapturePipe *capture)
{
  LogPipe *clone = log_pipe_clone(pipe);
  cr_assert(log_pipe_init(clone));

  log_pipe_init_instance(&capture->super, configuration);
  capture->super.queue = _capture_queue;
  capture->super.flags |= PIF_INITIALIZED;
  log_pipe_append(clone, &capture->super);
  return clone;
}

/* a snapshot taken in a pipe at @old_expr_path, resumed after a reload
 * into two instances of the block, at "source(s1)>log" (the one that
 * initialized it) and "source(s2)>log": which one gets the message, if
 * any, and whether it was resumed */
static gboolean
_resume_after_a_reload_into_two_instances(const gchar *old_expr_path, gint *count1, gint *count2)
{
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, NULL);
  CapturePipe capture1 = { 0 }, capture2 = { 0 };
  LogPipe *pipe1 = _new_filterx_pipe_with_block_into(block, &capture1);
  LogPipe *pipe2 = _clone_filterx_pipe_into(pipe1, &capture2);
  _place_instance(pipe1, "source(s1)>log");
  _place_instance(pipe2, "source(s2)>log");

  CapturePipe old_capture = { 0 };
  LogPipe *old_pipe = _new_filterx_pipe_into(&old_capture);
  old_pipe->expr_path = g_strdup(old_expr_path);
  FilterXEvalContext *snapshot = _snapshot_in_pipe(old_pipe);
  /* the reload tears the old configuration down */
  log_pipe_deinit(old_pipe);

  gboolean resumed = _resume_and_forward(snapshot, suspend);
  *count1 = capture1.count;
  *count2 = capture2.count;

  filterx_eval_context_free_dup(snapshot);
  _unplace_instance(pipe1);
  _unplace_instance(pipe2);
  _free_filterx_pipe(pipe1, &capture1);
  _free_filterx_pipe(pipe2, &capture2);
  log_msg_unref(old_capture.last_msg);
  log_pipe_unref(old_pipe);
  return resumed;
}

Test(filterx_continuation, test_resume_after_a_reload_continues_in_the_instance_at_the_same_place)
{
  gint count1, count2;

  cr_assert(_resume_after_a_reload_into_two_instances("source(s2)>log", &count1, &count2));
  cr_assert_eq(count1, 0);
  cr_assert_eq(count2, 1);
}

Test(filterx_continuation, test_resume_after_a_reload_drops_the_message_if_its_place_is_gone)
{
  gint count1, count2;

  /* the log path of the old pipe was removed by the reload */
  cr_assert_not(_resume_after_a_reload_into_two_instances("source(s3)>log", &count1, &count2));
  cr_assert_eq(count1, 0);
  cr_assert_eq(count2, 0);
  assert_grabbed_log_contains("FilterX block to resume is not in the configuration anymore");
}

Test(filterx_continuation, test_resume_after_a_reload_drops_the_message_if_its_place_runs_another_block)
{
  /* the new configuration has the aggregate in another filterx block, at
   * another place */
  FilterXExpr *suspend = _suspend_new("s");
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, suspend, NULL);
  cr_assert(filterx_expr_init(block, configuration));
  CapturePipe capture = { 0 };
  LogPipe *pipe = _new_filterx_pipe_into(&capture);
  _place_instance(pipe, "source(s1)>log");

  CapturePipe old_capture = { 0 };
  LogPipe *old_pipe = _new_filterx_pipe_into(&old_capture);
  old_pipe->expr_path = g_strdup("source(s1)>log");
  FilterXEvalContext *snapshot = _snapshot_in_pipe(old_pipe);
  log_pipe_deinit(old_pipe);

  cr_assert_not(_resume_and_forward(snapshot, suspend));
  cr_assert_eq(capture.count, 0);
  assert_grabbed_log_contains("FilterX block to resume is not in the configuration anymore");

  filterx_eval_context_free_dup(snapshot);
  _unplace_instance(pipe);
  _free_filterx_pipe(pipe, &capture);
  log_msg_unref(old_capture.last_msg);
  log_pipe_unref(old_pipe);
  _free_expr(block);
}

/*
 * Resuming in an atomic frame ("if atomic")
 */

/* sets a variable of the current scope to a string */
typedef struct _SetExpr
{
  FilterXExpr super;
  FilterXVariableHandle handle;
  gchar *value;
} SetExpr;

static FilterXObject *
_set_eval(FilterXExpr *s)
{
  SetExpr *self = (SetExpr *) s;
  FilterXScope *scope = filterx_eval_get_scope();
  gint idx = filterx_scope_variable_layout_get_index(scope->layout, self->handle);
  g_assert(idx >= 0);

  _trace_append("set");
  FilterXVariable *v = filterx_scope_lookup_variable_for_overwrite(scope, self->handle, idx);
  if (!v)
    v = filterx_scope_register_variable(scope,
                                        (self->handle & FILTERX_HANDLE_FLOATING_BIT) ? FX_VAR_FLOATING : FX_VAR_MESSAGE_TIED,
                                        self->handle, idx);
  FilterXObject *o = filterx_string_new(self->value, -1);
  filterx_scope_set_variable(scope, v, &o, TRUE);
  filterx_object_unref(o);
  return filterx_boolean_new(TRUE);
}

static void
_set_free(FilterXExpr *s)
{
  SetExpr *self = (SetExpr *) s;

  g_free(self->value);
  filterx_expr_free_method(s);
}

static FilterXExpr *
_set_new(FilterXVariableHandle handle, const gchar *value)
{
  SetExpr *self = g_new0(SetExpr, 1);

  filterx_expr_init_instance(&self->super, "test-set", FXE_WRITE);
  self->super.eval = _set_eval;
  self->super.walk_children = _leaf_walk;
  self->super.free_fn = _set_free;
  self->handle = handle;
  self->value = g_strdup(value);
  return &self->super;
}

/* a suspend that takes a snapshot, like aggregate() does for the first
 * message of a group */
static FilterXEvalContext *snapshot_taken;

static FilterXObject *
_snapshot_eval(FilterXExpr *s)
{
  FilterXObject *resume_value = filterx_eval_take_resume_value();
  if (resume_value)
    return _suspend_eval_with(s, resume_value);

  _trace_append(_as_suspend(s)->name);
  g_assert(!snapshot_taken);
  snapshot_taken = filterx_eval_context_dup(filterx_eval_get_context(), filterx_config_get(configuration)->global_env);
  return filterx_boolean_new(TRUE);
}

static FilterXExpr *
_snapshot_new(const gchar *name)
{
  FilterXExpr *self = _suspend_new(name);

  self->eval = _snapshot_eval;
  return self;
}

static FilterXVariableHandle block_var, frame_var, frame_floating;
static FilterXScopeVariableLayout *frame_test_layout;

static void
_setup_frame_test_variables(void)
{
  block_var = filterx_map_varname_to_handle("$block", FX_VAR_MESSAGE_TIED);
  frame_var = filterx_map_varname_to_handle("$frame", FX_VAR_MESSAGE_TIED);
  frame_floating = filterx_map_varname_to_handle("framevar", FX_VAR_FLOATING);
  FilterXVariableHandle handles[] = { block_var, frame_var, frame_floating };
  frame_test_layout = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
}

/* evaluates @block live on a fresh message, returns the snapshot taken in it */
static FilterXEvalContext *
_eval_and_take_snapshot(FilterXExpr *block, FilterXEvalResult expected_result)
{
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, frame_test_layout)
  {
    cr_assert_eq(filterx_eval_exec(&eval_context, block, NULL), expected_result);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);
  log_msg_unref(msg);

  FilterXEvalContext *snapshot = snapshot_taken;
  snapshot_taken = NULL;
  cr_assert_not_null(snapshot);
  g_string_truncate(trace, 0);
  return snapshot;
}

static FilterXEvalResult
_resume_snapshot(FilterXEvalContext *snapshot, FilterXExpr *suspend, gboolean value)
{
  FilterXEvalContext *outer_context = filterx_eval_get_context();
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  FilterXObject *resume_value = filterx_boolean_new(value);

  filterx_eval_set_context(snapshot);
  snapshot->path_options = &path_options;
  FilterXEvalResult result = filterx_eval_resume_continuation(snapshot, &_as_suspend(suspend)->continuation,
                                                              resume_value);
  /* what log_filterx_pipe_resume_and_forward() does with the message */
  filterx_eval_sync_message(snapshot, &snapshot->msg, &path_options);
  snapshot->path_options = NULL;
  filterx_eval_set_context(outer_context);

  filterx_object_unref(resume_value);
  return result;
}

static void
_assert_snapshot_message(FilterXEvalContext *snapshot, FilterXVariableHandle handle, const gchar *expected)
{
  NVHandle nv_handle = filterx_variable_handle_to_nv_handle(handle);
  gssize len;
  LogMessageValueType type;
  const gchar *value = log_msg_get_value_if_set_with_type(snapshot->msg, nv_handle, &len, &type);

  if (!expected)
    {
      cr_assert_null(value, "%s is set in the message", log_msg_get_value_name(nv_handle, NULL));
      return;
    }
  cr_assert_not_null(value, "%s is not set in the message", log_msg_get_value_name(nv_handle, NULL));
  cr_assert_eq(len, strlen(expected));
  cr_assert(memcmp(value, expected, len) == 0);
}

static gboolean
_snapshot_has_floating_value(FilterXEvalContext *snapshot, FilterXVariableHandle handle)
{
  gint idx = filterx_scope_variable_layout_get_index(snapshot->scope->layout, handle);
  FilterXVariable *v = filterx_scope_lookup_variable(snapshot->scope, handle, idx);
  return v && v->value;
}

/* $block = "b"; if atomic { $frame = "f"; framevar = "f"; snap; after } else { else }; c */
static FilterXExpr *
_if_atomic_block_new(FilterXExpr *snapshot)
{
  FilterXExpr *body = filterx_compound_expr_new_va(FALSE, _set_new(frame_var, "f"), _set_new(frame_floating, "f"),
                                                   snapshot, _trace_new("after"), NULL);
  FilterXExpr *conditional = filterx_conditional_new(filterx_atomic_new(body));
  filterx_conditional_set_false_branch(conditional, filterx_compound_expr_new_va(FALSE, _trace_new("else"), NULL));
  return filterx_compound_expr_new_va(FALSE, _set_new(block_var, "b"), conditional, _trace_new("c"), NULL);
}

Test(filterx_continuation, test_body_of_an_atomic_has_a_continuation_of_its_own)
{
  FilterXExpr *snapshot = _snapshot_new("snap");
  FilterXExpr *block = _if_atomic_block_new(snapshot);
  cr_assert(filterx_expr_init(block, configuration));

  /* the body, the atomic, the conditional, the block */
  const FilterXEvalContinuation *c = &_as_suspend(snapshot)->continuation;
  cr_assert(filterx_expr_is_compound(c->parent));
  cr_assert_eq(c->outer->statement_expr, c->parent);
  cr_assert_eq(c->outer->outer->statement_expr, c->outer->parent);
  cr_assert_eq(c->outer->outer->outer->parent, block);
  cr_assert_null(c->outer->outer->outer->outer);

  _free_expr(block);
}

Test(filterx_continuation, test_resume_in_an_atomic_commits_it_on_success)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  FilterXExpr *block = _if_atomic_block_new(snapshot_expr);
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *snapshot = _eval_and_take_snapshot(block, FXE_SUCCESS);
  cr_assert(filterx_scope_is_frame(snapshot->scope));

  cr_assert_eq(_resume_snapshot(snapshot, snapshot_expr, TRUE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "snap,after,c");
  cr_assert_not(filterx_scope_is_frame(snapshot->scope));
  _assert_snapshot_message(snapshot, block_var, "b");
  _assert_snapshot_message(snapshot, frame_var, "f");
  cr_assert(_snapshot_has_floating_value(snapshot, frame_floating));

  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_in_an_atomic_discards_it_on_failure)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  FilterXExpr *block = _if_atomic_block_new(snapshot_expr);
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *snapshot = _eval_and_take_snapshot(block, FXE_SUCCESS);

  /* the falsy resume value fails the body: the else branch runs */
  cr_assert_eq(_resume_snapshot(snapshot, snapshot_expr, FALSE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "snap,else,c");
  cr_assert_not(filterx_scope_is_frame(snapshot->scope));
  _assert_snapshot_message(snapshot, block_var, "b");
  _assert_snapshot_message(snapshot, frame_var, NULL);
  cr_assert_not(_snapshot_has_floating_value(snapshot, frame_floating));

  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

/* if atomic { $block = "outer"; if atomic { $frame = "f"; snap; } falsy; } c */
Test(filterx_continuation, test_resume_in_nested_atomics_closes_each)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  FilterXExpr *inner = filterx_conditional_new(filterx_atomic_new(
                                                 filterx_compound_expr_new_va(FALSE, _set_new(frame_var, "f"),
                                                     snapshot_expr, NULL)));
  FilterXExpr *outer_body = filterx_compound_expr_new_va(FALSE, _set_new(block_var, "outer"), inner,
                                                         _trace_new_ext("falsy", FALSE, FXC_UNSET), NULL);
  FilterXExpr *block = filterx_compound_expr_new_va(FALSE, filterx_conditional_new(filterx_atomic_new(outer_body)),
                                                    _trace_new("c"), NULL);
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *snapshot = _eval_and_take_snapshot(block, FXE_SUCCESS);
  cr_assert(filterx_scope_is_frame(snapshot->scope));
  cr_assert(filterx_scope_is_frame(snapshot->scope->parent_scope));

  /* the inner one commits, the outer one fails after it: nothing is left */
  cr_assert_eq(_resume_snapshot(snapshot, snapshot_expr, TRUE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "snap,falsy,c");
  cr_assert_not(filterx_scope_is_frame(snapshot->scope));
  _assert_snapshot_message(snapshot, block_var, NULL);
  _assert_snapshot_message(snapshot, frame_var, NULL);

  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

/*
 * Resuming in a named body called as name()
 */

/* filterx "@name" { $frame = "f"; @snapshot; after_@name }; */
static void
_define_body_with(const gchar *name, FilterXExpr *snapshot)
{
  gchar *after = g_strdup_printf("after_%s", name);
  FilterXExpr *assign = filterx_assign_new(filterx_msg_variable_expr_new("$frame"),
                                           filterx_literal_new(filterx_string_new("f", -1)));
  FilterXExpr *body = filterx_compound_expr_new_va(FALSE, assign, snapshot, _trace_new(after), NULL);
  g_free(after);

  GError *error = NULL;
  cr_assert(filterx_named_body_define(configuration, name, body, &error), "%s", error ? error->message : "");
}

static FilterXExpr *
_call_new(const gchar *name)
{
  GError *error = NULL;
  FilterXExpr *call = filterx_function_lookup(configuration, name, NULL, &error);

  cr_assert_not_null(call, "%s", error ? error->message : "");
  return call;
}

/* $block = "b"; @name(); c */
static FilterXExpr *
_caller_block_new(const gchar *name)
{
  return filterx_compound_expr_new_va(FALSE, _set_new(block_var, "b"), _call_new(name), _trace_new("c"), NULL);
}

Test(filterx_continuation, test_snapshot_in_a_called_body_keeps_the_call)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  _define_body_with("body", snapshot_expr);
  FilterXExpr *block = _caller_block_new("body");
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *snapshot = _eval_and_take_snapshot(block, FXE_SUCCESS);

  /* the body continues at its top, the caller after the call */
  cr_assert_null(_as_suspend(snapshot_expr)->continuation.outer);
  cr_assert_not_null(snapshot->call);
  cr_assert_null(snapshot->call->outer);
  cr_assert_not_null(snapshot->call->continuation);
  cr_assert_eq(snapshot->call->continuation->parent, block);
  cr_assert_eq(snapshot->call->continuation->statement_index, 1);
  /* the frame of the call has the layout of the body */
  cr_assert(filterx_scope_is_frame(snapshot->scope));
  cr_assert(snapshot->scope->layout != snapshot->scope->parent_scope->layout);

  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_in_a_called_body_continues_the_caller)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  _define_body_with("body", snapshot_expr);
  FilterXExpr *block = _caller_block_new("body");
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *snapshot = _eval_and_take_snapshot(block, FXE_SUCCESS);
  _assert_snapshot_message(snapshot, frame_var, "f");

  cr_assert_eq(_resume_snapshot(snapshot, snapshot_expr, TRUE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "snap,after_body,c");
  cr_assert_null(snapshot->call);
  cr_assert_not(filterx_scope_is_frame(snapshot->scope));
  _assert_snapshot_message(snapshot, block_var, "b");
  _assert_snapshot_message(snapshot, frame_var, "f");

  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

Test(filterx_continuation, test_failing_resume_in_a_called_body_discards_it_and_fails_the_caller)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  _define_body_with("body", snapshot_expr);
  FilterXExpr *block = _caller_block_new("body");
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *snapshot = _eval_and_take_snapshot(block, FXE_SUCCESS);

  /* a falsy statement fails the body, and the call fails the caller */
  cr_assert_eq(_resume_snapshot(snapshot, snapshot_expr, FALSE), FXE_FAILURE);
  cr_assert_str_eq(trace->str, "snap");
  cr_assert_null(snapshot->call);
  cr_assert_not(filterx_scope_is_frame(snapshot->scope));
  _assert_snapshot_message(snapshot, block_var, "b");
  _assert_snapshot_message(snapshot, frame_var, NULL);

  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_in_nested_calls_continues_each_caller)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  _define_body_with("inner", snapshot_expr);
  /* filterx "outer" { inner(); after_outer }; */
  FilterXExpr *outer = filterx_compound_expr_new_va(FALSE, _call_new("inner"), _trace_new("after_outer"), NULL);
  GError *error = NULL;
  cr_assert(filterx_named_body_define(configuration, "outer", outer, &error), "%s", error ? error->message : "");
  FilterXExpr *block = _caller_block_new("outer");
  cr_assert(filterx_expr_init(block, configuration));

  FilterXEvalContext *snapshot = _eval_and_take_snapshot(block, FXE_SUCCESS);
  cr_assert_not_null(snapshot->call);
  cr_assert_not_null(snapshot->call->outer);
  cr_assert_eq(snapshot->call->continuation->parent, outer);
  cr_assert_eq(snapshot->call->outer->continuation->parent, block);

  cr_assert_eq(_resume_snapshot(snapshot, snapshot_expr, TRUE), FXE_SUCCESS);
  cr_assert_str_eq(trace->str, "snap,after_inner,after_outer,c");
  cr_assert_null(snapshot->call);
  cr_assert_not(filterx_scope_is_frame(snapshot->scope));
  _assert_snapshot_message(snapshot, frame_var, "f");

  filterx_eval_context_free_dup(snapshot);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

Test(filterx_continuation, test_resume_after_a_reload_drops_a_snapshot_whose_call_is_gone)
{
  _setup_frame_test_variables();
  FilterXExpr *snapshot_expr = _snapshot_new("snap");
  _define_body_with("body", snapshot_expr);
  FilterXExpr *block = _caller_block_new("body");
  cr_assert(filterx_expr_init(block, configuration));

  CapturePipe old_capture = { 0 };
  LogPipe *old_pipe = _new_filterx_pipe_into(&old_capture);
  old_pipe->expr_path = g_strdup("source(s1)>log");
  /* the block at the same place has no such call */
  CapturePipe capture = { 0 };
  LogPipe *pipe = _new_filterx_pipe_into(&capture);
  FilterXEvalContext *snapshot = NULL;
  {
    LogMessage *msg = log_msg_new_empty();
    FilterXEvalContext eval_context, *prev_eval_context = NULL;
    FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, frame_test_layout)
    {
      eval_context.pipe = old_pipe;
      cr_assert_eq(filterx_eval_exec(&eval_context, block, NULL), FXE_SUCCESS);
    }
    FILTERX_EVAL_END_CONTEXT(eval_context);
    log_msg_unref(msg);
    snapshot = snapshot_taken;
    snapshot_taken = NULL;
  }
  log_pipe_deinit(old_pipe);

  _place_instance(pipe, "source(s1)>log");

  cr_assert_not(_resume_and_forward(snapshot, snapshot_expr));
  cr_assert_eq(capture.count, 0);
  assert_grabbed_log_contains("FilterX block to resume is not in the configuration anymore");
  /* left alone, to be freed */
  cr_assert_not_null(snapshot->call);

  filterx_eval_context_free_dup(snapshot);
  _unplace_instance(pipe);
  _free_filterx_pipe(pipe, &capture);
  log_msg_unref(old_capture.last_msg);
  log_pipe_unref(old_pipe);
  filterx_scope_variable_layout_free(frame_test_layout);
  _free_expr(block);
}

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
  configuration->log_level = 3;
  cfg_init(configuration);
  init_libtest_filterx();
  start_grabbing_messages();
  trace = g_string_new("");
}

static void
teardown(void)
{
  g_string_free(trace, TRUE);
  stop_grabbing_messages();
  /* the named bodies hold objects frozen in the environment of the test context */
  cfg_free(configuration);
  deinit_libtest_filterx();
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(filterx_continuation, .init = setup, .fini = teardown);
