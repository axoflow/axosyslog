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

#include <criterion/criterion.h>
#include <criterion/new/assert.h>
#include "libtest/filterx-lib.h"
#include "libtest/cr_template.h"

#include "filterx/filterx-eval.h"
#include "filterx/filterx-scope-var-layout.h"
#include "filterx/expr-atomic.h"
#include "filterx/expr-assign.h"
#include "filterx/expr-compound.h"
#include "filterx/expr-condition.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-variable.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "logpipe.h"

#include "apphook.h"
#include "scratch-buffers.h"

static FilterXScopeVariableLayout *test_layout;

static FilterXExpr *
_assign(const gchar *name, FilterXObject *value)
{
  FilterXExpr *lhs = name[0] == '$' ? filterx_msg_variable_expr_new(name + 1) : filterx_floating_variable_expr_new(name);
  return filterx_assign_new(lhs, filterx_literal_new(value));
}

static FilterXExpr *
_assign_str(const gchar *name, const gchar *value)
{
  return _assign(name, filterx_string_new(value, -1));
}

static FilterXExpr *
_false(void)
{
  return filterx_literal_new(filterx_boolean_new(FALSE));
}

static FilterXExpr *
_block(FilterXExpr *first, ...)
{
  FilterXExpr *block = filterx_compound_expr_new(FALSE);
  va_list args;

  va_start(args, first);
  for (FilterXExpr *expr = first; expr; expr = va_arg(args, FilterXExpr *))
    filterx_compound_expr_add_ref(block, expr);
  va_end(args);
  return block;
}

/* if atomic { @body } */
static FilterXExpr *
_if_atomic(FilterXExpr *body)
{
  return filterx_conditional_new(filterx_atomic_new(body));
}

/* runs @block in a fresh scope laid out for it, the scope stays around */
static FilterXObject *
_run(FilterXExpr *block)
{
  test_layout = filterx_scope_variable_layout_new(block);
  set_libtest_filterx_scope(filterx_scope_new(NULL, test_layout));

  FilterXObject *result = init_and_eval_expr(block);
  filterx_expr_unref(block);
  return result;
}

static FilterXObject *
_lookup(const gchar *name)
{
  FilterXVariableType type = name[0] == '$' ? FX_VAR_MESSAGE_TIED : FX_VAR_FLOATING;
  FilterXVariableHandle handle = filterx_map_varname_to_handle(name[0] == '$' ? name + 1 : name, type);
  FilterXScope *scope = filterx_eval_get_scope();

  gint idx = filterx_scope_variable_layout_get_index(scope->layout, handle);
  cr_assert(idx >= 0, "variable not in the layout: %s", name);

  FilterXVariable *v = filterx_scope_lookup_variable(scope, handle, idx);
  return v ? filterx_variable_get_value(v) : NULL;
}

static void
_assert_var_str(const gchar *name, const gchar *expected)
{
  FilterXObject *value = _lookup(name);

  cr_assert_not_null(value, "variable is unset: %s", name);
  assert_object_str_equals(value, expected);
  filterx_object_unref(value);
}

static void
_assert_var_unset(const gchar *name)
{
  FilterXObject *value = _lookup(name);

  cr_assert_null(value, "variable is set: %s", name);
}

static void
_assert_result(FilterXObject *result, gboolean expected)
{
  cr_assert_not_null(result);
  cr_assert_eq(filterx_object_truthy(result), expected);
  filterx_object_unref(result);
}

Test(expr_atomic, successful_body_is_committed)
{
  FilterXExpr *body = _block(_assign_str("x", "after"), _assign_str("y", "new"), NULL);
  FilterXObject *result = _run(_block(_assign_str("x", "before"), filterx_atomic_new(body), NULL));

  _assert_result(result, TRUE);
  _assert_var_str("x", "after");
  _assert_var_str("y", "new");
  cr_assert_eq(filterx_eval_get_error_count(), 0);
}

Test(expr_atomic, failing_body_is_rolled_back_with_its_errors)
{
  FilterXExpr *atomic = filterx_atomic_new(_block(_assign_str("x", "after"),
                                                  _assign_str("y", "new"),
                                                  _false(),
                                                  NULL));
  FilterXObject *result = _run(_block(_assign_str("x", "before"),
                                      filterx_conditional_new(atomic),
                                      NULL));

  /* an if without a matching branch */
  _assert_result(result, TRUE);
  _assert_var_str("x", "before");
  _assert_var_unset("y");
  cr_assert_eq(filterx_eval_get_error_count(), 0);
}

Test(expr_atomic, failing_body_makes_the_atomic_falsy)
{
  FilterXObject *result = _run(_block(filterx_atomic_new(_block(_false(), NULL)), NULL));

  /* FALSE, which fails the enclosing block, like a falsy statement */
  cr_assert_null(result);
  filterx_eval_clear_errors();
}

Test(expr_atomic, if_atomic_falls_through_to_the_next_branch)
{
  FilterXExpr *cond = _if_atomic(_block(_assign_str("x", "first"), _false(), NULL));
  FilterXExpr *elif = _if_atomic(_block(_assign_str("y", "second"), NULL));
  filterx_conditional_set_false_branch(cond, elif);

  FilterXObject *result = _run(_block(_assign_str("x", "before"), cond, NULL));

  _assert_result(result, TRUE);
  _assert_var_str("x", "before");
  _assert_var_str("y", "second");
  cr_assert_eq(filterx_eval_get_error_count(), 0);
}

Test(expr_atomic, failing_inner_frame_leaves_the_outer_one_alone)
{
  FilterXExpr *inner = _if_atomic(_block(_assign_str("x", "inner"), _false(), NULL));
  FilterXExpr *outer = filterx_atomic_new(_block(_assign_str("x", "outer"), inner, NULL));
  FilterXObject *result = _run(_block(_assign_str("x", "before"), outer, NULL));

  _assert_result(result, TRUE);
  _assert_var_str("x", "outer");
}

Test(expr_atomic, failing_outer_frame_drops_the_committed_inner_one)
{
  FilterXExpr *inner = filterx_atomic_new(_block(_assign_str("x", "inner"), NULL));
  FilterXExpr *outer = _if_atomic(_block(inner, _false(), NULL));
  FilterXObject *result = _run(_block(_assign_str("x", "before"), outer, NULL));

  _assert_result(result, TRUE);
  _assert_var_str("x", "before");
}

Test(expr_atomic, message_tied_variables_reach_the_message_only_when_committed)
{
  FilterXExpr *failing = _if_atomic(_block(_assign_str("$dropped", "value"), _false(), NULL));
  FilterXObject *result = _run(_block(filterx_atomic_new(_block(_assign_str("$kept", "value"), NULL)),
                                      failing,
                                      NULL));
  _assert_result(result, TRUE);

  FilterXEvalContext *context = filterx_eval_get_context();
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  LogMessage *msg = log_msg_ref(context->msg);

  filterx_scope_set_dirty(context->scope);
  filterx_scope_sync(context->scope, &msg, &path_options);

  cr_assert_str_eq(log_msg_get_value_by_name(msg, "kept", NULL), "value");
  cr_assert_not(log_msg_is_value_set(msg, log_msg_get_value_handle("dropped")));
  log_msg_unref(msg);
}

/* message changes made directly (e.g. set_pri()), with the acks of the path */

static gint acks;

static void
_count_ack(LogMessage *msg, AckType ack_type)
{
  acks++;
}

typedef struct
{
  LogMessage *msg;
  LogPathOptions path_options;
  LogMessage *saved_msg;
  const LogPathOptions *saved_path_options;
} DirectWriteFixture;

static void
_begin_direct_write(DirectWriteFixture *f)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  acks = 0;
  f->msg = create_sample_message();
  f->msg->ack_func = _count_ack;
  f->path_options = (LogPathOptions) LOG_PATH_OPTIONS_INIT;
  /* the ack the path owes for the message */
  log_msg_add_ack(f->msg, &f->path_options);

  f->saved_msg = context->msg;
  f->saved_path_options = context->path_options;
  context->msg = f->msg;
  context->path_options = &f->path_options;
  filterx_scope_set_message(context->scope, f->msg);
}

/* returns the message the path goes on with */
static LogMessage *
_end_direct_write(DirectWriteFixture *f)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  LogMessage *msg = context->msg;

  context->msg = f->saved_msg;
  context->path_options = f->saved_path_options;
  filterx_scope_set_message(context->scope, f->saved_msg);
  return msg;
}

static void
_write_message_directly(const gchar *value)
{
  LogMessage *msg = filterx_eval_make_message_writable(filterx_eval_get_context());
  log_msg_set_value_by_name(msg, "direct", value, -1);
}

static void
_assert_path_acks_once(DirectWriteFixture *f, LogMessage *msg)
{
  cr_assert_eq(acks, 0, "the message was acked before the path did");
  log_msg_ack(msg, &f->path_options, AT_PROCESSED);
  cr_assert_eq(acks, 1);
  log_msg_unref(msg);
}

Test(expr_atomic, discarded_direct_write_restores_the_message)
{
  DirectWriteFixture f;
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXAtomicFrame frame;

  _begin_direct_write(&f);
  log_msg_set_value_by_name(f.msg, "direct", "before", -1);

  gsize size = filterx_eval_get_atomic_frame_size(context, NULL);
  FilterXScope *scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &frame, NULL, scope, size);
  _write_message_directly("after");
  cr_assert_neq(context->msg, f.msg);
  filterx_eval_discard_atomic(context, &frame, TRUE);

  LogMessage *msg = _end_direct_write(&f);
  cr_assert_eq(msg, f.msg);
  cr_assert_str_eq(log_msg_get_value_by_name(msg, "direct", NULL), "before");
  _assert_path_acks_once(&f, msg);
}

Test(expr_atomic, committed_direct_write_keeps_the_clone)
{
  DirectWriteFixture f;
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXAtomicFrame frame;

  _begin_direct_write(&f);
  log_msg_set_value_by_name(f.msg, "direct", "before", -1);

  gsize size = filterx_eval_get_atomic_frame_size(context, NULL);
  FilterXScope *scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &frame, NULL, scope, size);
  _write_message_directly("after");
  filterx_eval_commit_atomic(context, &frame);

  LogMessage *msg = _end_direct_write(&f);
  cr_assert_neq(msg, f.msg);
  cr_assert_str_eq(log_msg_get_value_by_name(msg, "direct", NULL), "after");
  _assert_path_acks_once(&f, msg);
}

Test(expr_atomic, nested_direct_writes_roll_back_to_the_outer_frame)
{
  DirectWriteFixture f;
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXAtomicFrame outer, inner;

  _begin_direct_write(&f);
  log_msg_set_value_by_name(f.msg, "direct", "before", -1);

  gsize size = filterx_eval_get_atomic_frame_size(context, NULL);
  FilterXScope *outer_scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &outer, NULL, outer_scope, size);
  _write_message_directly("outer");

  FilterXScope *inner_scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &inner, NULL, inner_scope, size);
  _write_message_directly("inner");
  filterx_eval_discard_atomic(context, &inner, TRUE);
  cr_assert_str_eq(log_msg_get_value_by_name(context->msg, "direct", NULL), "outer");

  filterx_eval_begin_atomic(context, &inner, NULL, inner_scope, size);
  _write_message_directly("inner");
  filterx_eval_commit_atomic(context, &inner);
  cr_assert_str_eq(log_msg_get_value_by_name(context->msg, "direct", NULL), "inner");

  filterx_eval_discard_atomic(context, &outer, TRUE);

  LogMessage *msg = _end_direct_write(&f);
  cr_assert_eq(msg, f.msg);
  cr_assert_str_eq(log_msg_get_value_by_name(msg, "direct", NULL), "before");
  _assert_path_acks_once(&f, msg);
}

Test(expr_atomic, inner_commit_hands_the_message_to_the_outer_frame)
{
  DirectWriteFixture f;
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXAtomicFrame outer, inner;

  _begin_direct_write(&f);
  log_msg_set_value_by_name(f.msg, "direct", "before", -1);

  gsize size = filterx_eval_get_atomic_frame_size(context, NULL);
  FilterXScope *outer_scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &outer, NULL, outer_scope, size);
  FilterXScope *inner_scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &inner, NULL, inner_scope, size);
  _write_message_directly("inner");
  filterx_eval_commit_atomic(context, &inner);
  filterx_eval_discard_atomic(context, &outer, TRUE);

  LogMessage *msg = _end_direct_write(&f);
  cr_assert_eq(msg, f.msg);
  cr_assert_str_eq(log_msg_get_value_by_name(msg, "direct", NULL), "before");
  _assert_path_acks_once(&f, msg);
}

Test(expr_atomic, nested_commits_keep_the_inner_clone)
{
  DirectWriteFixture f;
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXAtomicFrame outer, inner;

  _begin_direct_write(&f);
  log_msg_set_value_by_name(f.msg, "direct", "before", -1);

  gsize size = filterx_eval_get_atomic_frame_size(context, NULL);
  FilterXScope *outer_scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &outer, NULL, outer_scope, size);
  cr_assert(filterx_scope_is_frame(outer_scope));
  cr_assert_not(filterx_scope_has_message_of_its_own(outer_scope));
  _write_message_directly("outer");
  cr_assert(filterx_scope_has_message_of_its_own(outer_scope));
  LogMessage *outer_msg = context->msg;

  FilterXScope *inner_scope = g_alloca(size);
  filterx_eval_begin_atomic(context, &inner, NULL, inner_scope, size);
  cr_assert_eq(inner_scope->msg, outer_msg);
  _write_message_directly("inner");
  cr_assert_neq(context->msg, outer_msg);
  filterx_eval_commit_atomic(context, &inner);
  cr_assert_eq(outer_scope->msg, context->msg);
  filterx_eval_commit_atomic(context, &outer);

  LogMessage *msg = _end_direct_write(&f);
  cr_assert_neq(msg, f.msg);
  cr_assert_str_eq(log_msg_get_value_by_name(msg, "direct", NULL), "inner");
  _assert_path_acks_once(&f, msg);
}

static FilterXVariable *
_lookup_first(FilterXScope *scope)
{
  return filterx_scope_lookup_variable(scope, scope->layout->handles[0], 0);
}

/* the scope of an earlier block with a declared variable in its only slot,
 * and that of the current block, which has not touched the variable yet */
static void
_new_scopes_with_declared_variable(FilterXScope **owner, FilterXScope **block)
{
  FilterXVariableHandle handles[] = { filterx_map_varname_to_handle("declared", FX_VAR_DECLARED_FLOATING) };
  test_layout = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  *owner = filterx_scope_new(NULL, test_layout);
  FilterXVariable *v = filterx_scope_register_variable(*owner, FX_VAR_DECLARED_FLOATING, handles[0], 0);
  FilterXObject *value = filterx_string_new("value", -1);
  filterx_scope_set_variable(*owner, v, &value, TRUE);
  filterx_object_unref(value);

  *block = filterx_scope_new(*owner, test_layout);
}

static gboolean
_count_variables(FilterXVariable *variable, gpointer user_data)
{
  (*(gint *) user_data)++;
  return TRUE;
}

Test(expr_atomic, discarded_frame_leaves_the_variable_of_an_earlier_block_alone)
{
  FilterXScope *owner, *block;
  _new_scopes_with_declared_variable(&owner, &block);

  gsize size = filterx_scope_get_frame_alloc_size(block, NULL);
  FilterXScope *frame = g_alloca(size);
  filterx_scope_begin_frame(frame, size, block, NULL);
  cr_assert_not_null(_lookup_first(frame));
  filterx_scope_discard_frame(frame);

  FilterXVariable *v = _lookup_first(block);
  cr_assert_not_null(v);
  assert_object_str_equals(filterx_variable_borrow_value(v), "value");

  filterx_scope_free(block);
  filterx_scope_free(owner);
}

Test(expr_atomic, committed_unset_hides_the_variable_of_an_earlier_block)
{
  FilterXScope *owner, *block;
  _new_scopes_with_declared_variable(&owner, &block);

  gsize size = filterx_scope_get_frame_alloc_size(block, NULL);
  FilterXScope *frame = g_alloca(size);
  filterx_scope_begin_frame(frame, size, block, NULL);
  filterx_scope_unset_variable(frame, _lookup_first(frame));
  filterx_scope_commit_frame(frame);

  FilterXVariable *v = _lookup_first(block);
  cr_assert_not_null(v);
  cr_assert_null(filterx_variable_borrow_value(v));

  gint num_variables = 0;
  cr_assert(filterx_scope_foreach_variable_readonly(block, _count_variables, &num_variables));
  cr_assert_eq(num_variables, 0);

  filterx_scope_free(block);
  filterx_scope_free(owner);
}

Test(expr_atomic, committed_frame_of_a_read_only_block_leaves_the_borrowed_variables_alone)
{
  FilterXVariableHandle handles[] =
  {
    filterx_map_varname_to_handle("declared1", FX_VAR_DECLARED_FLOATING),
    filterx_map_varname_to_handle("declared2", FX_VAR_DECLARED_FLOATING),
  };
  test_layout = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  test_layout->read_only = TRUE;

  FilterXScope *block = filterx_scope_new(NULL, test_layout);
  FilterXVariable *v = filterx_scope_register_variable(block, FX_VAR_DECLARED_FLOATING, test_layout->handles[0], 0);
  FilterXObject *value = filterx_string_new("value", -1);
  filterx_scope_set_variable(block, v, &value, TRUE);
  guint32 ref_cnt = value->ref_cnt;

  gsize size = filterx_scope_get_frame_alloc_size(block, NULL);
  FilterXScope *frame = g_alloca(size);
  filterx_scope_begin_frame(frame, size, block, NULL);
  v = _lookup_first(frame);
  cr_assert(v->borrowed);
  filterx_scope_register_variable(frame, FX_VAR_DECLARED_FLOATING, test_layout->handles[1], 1);
  filterx_scope_commit_frame(frame);

  v = _lookup_first(block);
  cr_assert_not(v->borrowed);
  cr_assert_eq(filterx_variable_borrow_value(v), value);
  cr_assert_eq(value->ref_cnt, ref_cnt);
  /* that of the frame was new, so it is committed */
  cr_assert_eq(block->variables_used, 2);

  filterx_object_unref(value);
  filterx_scope_free(block);
}

static void
setup(void)
{
  app_startup();
  init_libtest_filterx();
}

static void
teardown(void)
{
  scratch_buffers_explicit_gc();
  deinit_libtest_filterx();
  filterx_scope_variable_layout_free(test_layout);
  test_layout = NULL;
  app_shutdown();
}

TestSuite(expr_atomic, .init = setup, .fini = teardown);
