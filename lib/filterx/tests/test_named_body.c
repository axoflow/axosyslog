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

#include "filterx/filterx-named-body.h"
#include "filterx/filterx-pipe.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-scope-var-layout.h"
#include "filterx/expr-function.h"
#include "filterx/expr-assign.h"
#include "filterx/expr-compound.h"
#include "filterx/expr-done.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-variable.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "cfg.h"
#include "cfg-parser.h"
#include "apphook.h"
#include "scratch-buffers.h"

static FilterXScopeVariableLayout *test_layout;

static FilterXExpr *
_var(const gchar *name)
{
  return name[0] == '$' ? filterx_msg_variable_expr_new(name + 1) : filterx_floating_variable_expr_new(name);
}

static FilterXExpr *
_assign_str(const gchar *name, const gchar *value)
{
  return filterx_assign_new(_var(name), filterx_literal_new(filterx_string_new(value, -1)));
}

static FilterXExpr *
_declare_str(const gchar *name, const gchar *value)
{
  FilterXExpr *var = _var(name);
  filterx_variable_expr_declare(var, configuration);
  return filterx_assign_new(var, filterx_literal_new(filterx_string_new(value, -1)));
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

static void
_define(const gchar *name, FilterXExpr *body)
{
  GError *error = NULL;

  cr_assert(filterx_named_body_define(configuration, name, body, &error), "%s", error ? error->message : "");
}

static FilterXExpr *
_call(const gchar *name)
{
  GError *error = NULL;
  FilterXExpr *call = filterx_function_lookup(configuration, name, NULL, &error);

  cr_assert_not_null(call, "%s", error ? error->message : "");
  return call;
}

/* evaluates an initialized @block in a fresh scope laid out for it, the
 * scope stays around */
static FilterXObject *
_eval_initialized(FilterXExpr *block)
{
  FilterXScopeVariableLayout *old_layout = test_layout;

  test_layout = filterx_scope_variable_layout_new(block);
  set_libtest_filterx_scope(filterx_scope_new(NULL, test_layout));
  filterx_scope_variable_layout_free(old_layout);

  return filterx_expr_eval(block);
}

/* runs @block like a FilterX pipe does: initialized first, as its layout
 * includes the variables of the bodies it calls */
static FilterXObject *
_run(FilterXExpr *block)
{
  cr_assert(filterx_expr_init(block, configuration));
  FilterXObject *result = _eval_initialized(block);
  filterx_expr_deinit(block, configuration);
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

Test(named_body, successful_call_commits_message_and_declared_variables)
{
  _define("body", _block(_assign_str("$out", "body"),
                         _declare_str("declared", "body"),
                         _assign_str("local", "body"),
                         NULL));

  FilterXObject *result = _run(_block(_assign_str("$out", "caller"),
                                      _assign_str("local", "caller"),
                                      _call("body"),
                                      NULL));
  cr_assert_not_null(result);
  cr_assert(filterx_object_truthy(result));
  filterx_object_unref(result);

  _assert_var_str("$out", "body");
  _assert_var_str("declared", "body");
  /* the floating variables of the body are its own */
  _assert_var_str("local", "caller");
}

Test(named_body, floating_variables_of_the_caller_are_not_visible_in_the_body)
{
  _define("body", _block(filterx_assign_new(_var("$out"), _var("local")), NULL));

  FilterXObject *result = _run(_block(_assign_str("$out", "caller"),
                                      _assign_str("local", "caller"),
                                      _call("body"),
                                      NULL));
  cr_assert_null(result);
  _assert_var_str("$out", "caller");
}

Test(named_body, failing_call_discards_its_changes_and_keeps_its_errors)
{
  _define("body", _block(_assign_str("$out", "body"), _assign_str("$new", "body"), _false(), NULL));

  FilterXObject *result = _run(_block(_assign_str("$out", "caller"), _call("body"), NULL));
  cr_assert_null(result);
  cr_assert_gt(filterx_eval_get_error_count(), 0);

  _assert_var_str("$out", "caller");
  _assert_var_unset("$new");
}

Test(named_body, done_returns_from_the_body)
{
  _define("body", _block(_assign_str("$out", "early"), filterx_expr_done(), _assign_str("$out", "late"), NULL));

  FilterXObject *result = _run(_block(_call("body"), _assign_str("$after", "yes"), NULL));
  cr_assert_not_null(result);
  cr_assert(filterx_object_truthy(result));
  filterx_object_unref(result);

  _assert_var_str("$out", "early");
  _assert_var_str("$after", "yes");
}

Test(named_body, callers_with_different_layouts_share_the_body)
{
  _define("body", _block(_assign_str("$out", "body"), NULL));

  FilterXExpr *caller1 = _block(_assign_str("a", "a"), _assign_str("b", "b"), _call("body"), NULL);
  FilterXExpr *caller2 = _block(_assign_str("$zzz", "z"), _call("body"), NULL);
  cr_assert(filterx_expr_init(caller1, configuration));
  cr_assert(filterx_expr_init(caller2, configuration));

  FilterXObject *result = _eval_initialized(caller1);
  cr_assert_not_null(result);
  filterx_object_unref(result);
  _assert_var_str("$out", "body");
  _assert_var_str("a", "a");

  result = _eval_initialized(caller2);
  cr_assert_not_null(result);
  filterx_object_unref(result);
  _assert_var_str("$out", "body");
  _assert_var_str("$zzz", "z");

  filterx_expr_deinit(caller1, configuration);
  filterx_expr_deinit(caller2, configuration);
  filterx_expr_unref(caller1);
  filterx_expr_unref(caller2);
}

Test(named_body, nested_calls_commit_through_the_middle_body)
{
  _define("inner", _block(_assign_str("$inner", "inner"), NULL));
  _define("outer", _block(_call("inner"), _assign_str("$outer", "outer"), NULL));

  FilterXObject *result = _run(_block(_call("outer"), NULL));
  cr_assert_not_null(result);
  filterx_object_unref(result);

  _assert_var_str("$inner", "inner");
  _assert_var_str("$outer", "outer");
}

Test(named_body, calls_are_found_by_their_site)
{
  _define("one", _block(_assign_str("$out", "1"), NULL));
  _define("two", _block(_assign_str("$out", "2"), NULL));

  FilterXExpr *calls[] = { _call("one"), _call("two"), _call("one") };
  FilterXExpr *block = _block(calls[0], _block(calls[1], calls[2], NULL), NULL);

  cr_assert(filterx_expr_init(block, configuration));
  filterx_named_body_index_calls(block);

  cr_assert_eq(filterx_named_body_find_call(block, "one", 0), calls[0]);
  cr_assert_eq(filterx_named_body_find_call(block, "one", 1), calls[2]);
  cr_assert_null(filterx_named_body_find_call(block, "one", 2));
  cr_assert_eq(filterx_named_body_find_call(block, "two", 0), calls[1]);
  cr_assert_null(filterx_named_body_find_call(block, "three", 0));

  filterx_expr_deinit(block, configuration);
  filterx_expr_unref(block);
}

Test(named_body, invalid_definitions_are_rejected)
{
  GError *error = NULL;

  _define("body", _block(NULL));

  cr_assert_not(filterx_named_body_define(configuration, "body", _block(NULL), &error));
  cr_assert_not_null(error);
  g_clear_error(&error);

  cr_assert_not(filterx_named_body_define(configuration, "a-b", _block(NULL), &error));
  cr_assert_not_null(error);
  g_clear_error(&error);

  cr_assert_not(filterx_named_body_define(configuration, "len", _block(NULL), &error));
  cr_assert_not_null(error);
  g_clear_error(&error);
}

Test(named_body, call_with_arguments_is_rejected)
{
  GError *error = NULL;

  _define("body", _block(NULL));

  GList *args = g_list_append(NULL, filterx_function_arg_new(NULL, _false()));
  cr_assert_null(filterx_function_lookup(configuration, "body", args, &error));
  cr_assert_not_null(error);
  g_clear_error(&error);
}

static gboolean
_parse(const gchar *config)
{
  CfgLexer *lexer = cfg_lexer_new_buffer(configuration, config, strlen(config));
  gpointer parsed = NULL;

  return cfg_run_parser(configuration, lexer, &main_parser, &parsed, NULL);
}

Test(named_body, definition_is_parsed_at_the_top_level)
{
  cr_assert(_parse("filterx \"body\" { $out = \"body\"; };"
                   "log { filterx { body(); }; };"));
  cr_assert_not_null(filterx_named_body_lookup(configuration, "body"));

  cr_assert_not(_parse("filterx \"body\" { $out = \"again\"; };"));
}

Test(named_body, a_reference_to_an_unknown_body_fails_to_initialize)
{
  LogPipe *pipe = log_filterx_pipe_new_body_reference("no_such_body", configuration);

  cr_assert_not(log_pipe_init(pipe));
  log_pipe_unref(pipe);
}

/* filterx("name"); in a log path, and its clones, share the body with its
 * calls: it stays initialized as long as any of them is */
Test(named_body, references_and_calls_share_the_body)
{
  _define("shared_body", _block(_assign_str("$out", "set"), NULL));

  LogPipe *pipe = log_filterx_pipe_new_body_reference("shared_body", configuration);
  cr_assert(log_pipe_init(pipe));
  LogPipe *clone = log_pipe_clone(pipe);
  cr_assert(log_pipe_init(clone));

  FilterXExpr *caller = _block(_call("shared_body"), NULL);
  cr_assert(filterx_expr_init(caller, configuration));

  cr_assert(log_pipe_deinit(pipe));
  cr_assert(log_pipe_deinit(clone));
  FilterXObject *result = _eval_initialized(caller);
  cr_assert(filterx_object_truthy(result));
  filterx_object_unref(result);
  _assert_var_str("$out", "set");

  filterx_expr_deinit(caller, configuration);
  filterx_expr_unref(caller);
  log_pipe_unref(clone);
  log_pipe_unref(pipe);
}

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
  init_libtest_filterx();
}

static void
teardown(void)
{
  scratch_buffers_explicit_gc();
  /* the bodies hold objects frozen in the environment of the test context */
  cfg_free(configuration);
  configuration = NULL;
  deinit_libtest_filterx();
  filterx_scope_variable_layout_free(test_layout);
  test_layout = NULL;
  app_shutdown();
}

TestSuite(named_body, .init = setup, .fini = teardown);
