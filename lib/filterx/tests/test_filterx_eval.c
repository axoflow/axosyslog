/*
 * Copyright (c) 2025 Axoflow
 * Copyright (c) 2025 Attila Szakacs <attila.szakacs@axoflow.com>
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
#include "scratch-buffers.h"
#include "apphook.h"
#include "cfg.h"

#include "filterx/filterx-eval.h"
#include "filterx/filterx-config.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-compound.h"
#include "filterx/expr-variable.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "filterx/json-repr.h"
#include "libtest/filterx-lib.h"
#include "libtest/grab-logging.h"

/* the environment of the configuration the tests run under */
static FilterXEnvironment *
_config_env(void)
{
  return filterx_config_get(configuration)->global_env;
}

static FilterXExpr *
_create_embedded_exprs(gint depth, gboolean set_location)
{
  g_assert(depth > 0);

  FilterXExpr *fx_root = filterx_dummy_error_new("Dummy error");
  if (set_location)
    filterx_test_expr_set_location_with_text(fx_root, "syslog-ng.conf", 0, 0, 0, 10, "dummy-error-0");

  for (gint i = 0; i < depth - 1; i++)
    {
      fx_root = filterx_expr_wrapper_new(fx_root);

      GString *text = scratch_buffers_alloc();
      g_string_printf(text, "dummy-error-%d", i + 1);

      if (set_location)
        filterx_test_expr_set_location_with_text(fx_root, "syslog-ng.conf", i + 1, 0, i + 1, text->len - 1, text->str);
    }
  filterx_expr_init(fx_root, configuration);
  return fx_root;
}

static void
_assert_error_in_logs(gint index)
{
  GString *error_log = scratch_buffers_alloc();

  if (index == 0)
    {
      g_string_printf(error_log,
                      "FILTERX ERROR; err_idx='[1/%d]', expr='syslog-ng.conf:0:0|\t"
                      "dummy-error-0', error='Dummy error'",
                      FILTERX_CONTEXT_ERROR_STACK_SIZE);
      assert_grabbed_log_contains(error_log->str);
      return;
    }

  g_string_printf(error_log,
                  "FILTERX ERROR; err_idx='[%d/%d]', expr='syslog-ng.conf:%d:0|\t"
                  "dummy-error-%d', error='Failed to evaluate non-literal: Failed to evaluate expression'",
                  index + 1, FILTERX_CONTEXT_ERROR_STACK_SIZE, index, index);
  assert_grabbed_log_contains(error_log->str);
}

Test(filterx_eval, test_filterx_eval_full_error_stack)
{
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, NULL)
  {
    FilterXExpr *expr = _create_embedded_exprs(FILTERX_CONTEXT_ERROR_STACK_SIZE, TRUE);

    cr_assert(eq(int, filterx_eval_exec(&eval_context, expr, NULL), FXE_FAILURE));

    for (gint i = 0; i < FILTERX_CONTEXT_ERROR_STACK_SIZE; i++)
      _assert_error_in_logs(i);

    filterx_expr_deinit(expr, configuration);
    filterx_expr_unref(expr);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  log_msg_unref(msg);
}

Test(filterx_eval, test_filterx_eval_error_stack_overflow)
{
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, NULL)
  {
    FilterXExpr *expr = _create_embedded_exprs(FILTERX_CONTEXT_ERROR_STACK_SIZE + 1, TRUE);

    cr_assert(eq(int, filterx_eval_exec(&eval_context, expr, NULL), FXE_FAILURE));

    assert_grabbed_log_contains("FilterX: Reached maximum error stack size.");

    for (gint i = 0; i < FILTERX_CONTEXT_ERROR_STACK_SIZE; i++)
      _assert_error_in_logs(i);

    filterx_expr_deinit(expr, configuration);
    filterx_expr_unref(expr);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  log_msg_unref(msg);
}

static void
_assert_message_of_the_next_scope(FilterXEvalContext *prev_eval_context, LogMessage *msg, gboolean owns_msg)
{
  FilterXEvalContext eval_context;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, NULL)
  {
    cr_assert(eq(ptr, eval_context.scope->msg, msg));
    cr_assert(eval_context.scope->owns_msg == owns_msg);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);
}

/* a reference of its own would cost every filterx block two atomic operations */
Test(filterx_eval, test_filterx_eval_scope_borrows_the_message_of_the_previous_context)
{
  LogMessage *msg = log_msg_new_empty();
  LogMessage *other_msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, NULL)
  {
    cr_assert(eval_context.scope->owns_msg);

    _assert_message_of_the_next_scope(&eval_context, msg, FALSE);
    _assert_message_of_the_next_scope(&eval_context, other_msg, TRUE);
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  log_msg_unref(other_msg);
  log_msg_unref(msg);
}

Test(filterx_eval, test_filterx_eval_context_dup_creates_independent_snapshot)
{
  FilterXVariableHandle handles[] = { filterx_map_varname_to_handle("floatvar", FX_VAR_DECLARED_FLOATING) };
  FilterXScopeVariableLayout *layout = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;
  FilterXEvalContext *dup_context = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, layout)
  {
    FilterXVariable *v = filterx_scope_register_variable(eval_context.scope, FX_VAR_DECLARED_FLOATING, handles[0], 0);
    FilterXObject *o = filterx_boolean_new(TRUE);
    filterx_scope_set_variable(eval_context.scope, v, &o, TRUE);
    filterx_object_unref(o);

    dup_context = filterx_eval_context_dup(&eval_context, _config_env());
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  log_msg_unref(msg);
  filterx_scope_variable_layout_free(layout);

  cr_assert_not_null(dup_context);
  cr_assert_null(dup_context->previous_context);
  /* an arena of its own, not the thread's */
  cr_assert_not_null(dup_context->private_allocator);
  cr_assert_eq(dup_context->allocator, dup_context->private_allocator);
  cr_assert_eq(dup_context->allocator->id, FILTERX_ALLOCATOR_ID_PRIVATE);

  FilterXVariable *dup_var = filterx_scope_lookup_variable(dup_context->scope, handles[0], 0);
  cr_assert_not_null(dup_var);
  cr_assert(filterx_boolean_get_value(dup_var->value));

  filterx_eval_context_free_dup(dup_context);
}

/* only the inner dict is in a variable: the weak_refs entry of the context
 * is what keeps the outer one alive */
Test(filterx_eval, test_filterx_eval_context_dup_keeps_cloned_parent_containers_alive)
{
  FilterXVariableHandle handles[] = { filterx_map_varname_to_handle("nested", FX_VAR_DECLARED_FLOATING) };
  FilterXScopeVariableLayout *layout = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context, *prev_eval_context = NULL;
  FilterXEvalContext *dup_context = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, prev_eval_context, msg, layout)
  {
    FilterXObject *r = filterx_object_from_json("{\"c\":{\"cc\":{\"ccc\":\"orig\"}}}", -1, NULL);
    cr_assert(filterx_object_is_ref(r));

    FilterXObject *c = filterx_object_getattr_string(r, "c");
    FilterXObject *cc = filterx_object_getattr_string(c, "cc");
    cr_assert(filterx_object_is_ref(cc));

    filterx_object_unref(r);
    filterx_object_unref(c);

    FilterXVariable *v = filterx_scope_register_variable(eval_context.scope, FX_VAR_DECLARED_FLOATING, handles[0], 0);
    filterx_scope_set_variable(eval_context.scope, v, &cc, TRUE);
    filterx_object_unref(cc);

    dup_context = filterx_eval_context_dup(&eval_context, _config_env());
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  /* the original context -- and whatever it was protecting via weak_refs --
   * is now completely gone */
  log_msg_unref(msg);
  filterx_scope_variable_layout_free(layout);

  FilterXVariable *dup_var = filterx_scope_lookup_variable(dup_context->scope, handles[0], 0);
  cr_assert_not_null(dup_var);
  FilterXObject *cc_dup = filterx_variable_get_value(dup_var);
  cr_assert(filterx_object_is_ref(cc_dup));

  /* mutating the deepest clone walks up through its (also cloned) ancestors
   * via parent_container; if those ancestors weren't kept alive
   * independently of the original (now-gone) context, this reads freed
   * memory */
  FilterXObject *new_value = filterx_string_new("changed", -1);
  cr_assert(filterx_object_setattr_string(cc_dup, "ccc", &new_value));
  filterx_object_unref(new_value);

  filterx_object_unref(cc_dup);
  filterx_eval_context_free_dup(dup_context);
}

/* a filterx block starts at a fork point, and the fork ends while the block
 * runs: it keeps its allocations, but its saved position must not linger for
 * the enclosing block to trip over when that restores its own */
Test(filterx_eval, test_filterx_eval_fork_ending_within_a_context_drops_its_allocator_position)
{
  LogMessage *msg = log_msg_new_empty();
  FilterXScope *root_scope = filterx_scope_new(NULL, NULL);
  FilterXScope *outer_scope = filterx_scope_new(root_scope, NULL);
  FilterXScope *inner_scope = filterx_scope_new(outer_scope, NULL);
  FilterXEvalContext root, outer, inner;

  filterx_eval_begin_context(&root, NULL, root_scope, msg);
  FilterXAllocator *allocator = root.allocator;
  gint base_position = allocator->position_index;

  filterx_scope_mark_fork_point(root_scope);
  filterx_eval_begin_context(&outer, &root, outer_scope, msg);
  cr_assert(eq(int, allocator->position_index, base_position + 1));

  filterx_scope_mark_fork_point(outer_scope);
  filterx_eval_begin_context(&inner, &outer, inner_scope, msg);
  cr_assert(eq(int, allocator->position_index, base_position + 2));
  cr_assert_not_null(filterx_allocator_malloc(allocator, 64, 64));

  /* the fork of the outer scope ends while the inner context runs */
  filterx_scope_unmark_fork_point(outer_scope);
  filterx_eval_end_context(&inner);
  cr_assert(eq(int, allocator->position_index, base_position + 1));

  /* the root scope is still forked: the outer context rolls back */
  filterx_eval_end_context(&outer);
  cr_assert(eq(int, allocator->position_index, base_position));

  filterx_scope_unmark_fork_point(root_scope);
  filterx_eval_end_context(&root);

  filterx_scope_free(inner_scope);
  filterx_scope_free(outer_scope);
  filterx_scope_free(root_scope);
  log_msg_unref(msg);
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
}

static void
teardown(void)
{
  stop_grabbing_messages();
  deinit_libtest_filterx();
  cfg_free(configuration);
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(filterx_eval, .init = setup, .fini = teardown);
