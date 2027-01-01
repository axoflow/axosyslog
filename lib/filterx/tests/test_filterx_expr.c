/*
 * Copyright (c) 2023 Balazs Scheidler <balazs.scheidler@axoflow.com>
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
#include "libtest/cr_template.h"

#include "filterx/filterx-scope.h"
#include "filterx/filterx-eval.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-template.h"
#include "filterx/expr-literal-container.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "filterx/object-dict.h"
#include "filterx/object-list.h"
#include "filterx/json-repr.h"
#include "filterx/filterx-sequence.h"
#include "filterx/filterx-mapping.h"
#include "filterx/expr-assign.h"
#include "filterx/expr-plus-assign.h"
#include "filterx/expr-variable.h"
#include "filterx/expr-setattr.h"
#include "filterx/expr-getattr.h"
#include "filterx/expr-set-subscript.h"
#include "filterx/expr-get-subscript.h"
#include "filterx/func-cache-json-file.h"
#include "filterx/func-str.h"
#include "filterx/expr-arithmetic-operators.h"
#include "filterx/expr-membership.h"

#include "apphook.h"
#include "scratch-buffers.h"

#include "libtest/filterx-lib.h"

#include <unistd.h>
#include <glib/gstdio.h>

static void
_assert_int_value_and_unref(FilterXObject *object, gint64 expected_value)
{
  gint64 value;
  cr_assert(filterx_integer_unwrap(object, &value));
  cr_assert(eq(i64, value, expected_value));
  filterx_object_unref(object);
}

static FilterXExpr *
_int_literal(gint64 value)
{
  return filterx_literal_new(filterx_integer_new(value));
}

Test(filterx_expr, test_filterx_expr_construction_and_free)
{
  FilterXExpr *fexpr = filterx_expr_new();

  filterx_expr_unref(fexpr);
}

Test(filterx_expr, test_filterx_literal_evaluates_to_the_literal_object)
{
  FilterXExpr *fexpr = filterx_literal_new(filterx_integer_new(42));
  FilterXObject *fobj = init_and_eval_expr(fexpr);

  assert_marshaled_object(fobj, "42", LM_VT_INTEGER);

  filterx_expr_unref(fexpr);
  filterx_object_unref(fobj);
}

Test(filterx_expr, test_filterx_template_evaluates_to_the_expanded_value)
{
  FilterXExpr *fexpr = filterx_template_new(compile_template("$HOST $PROGRAM"));
  FilterXObject *fobj = init_and_eval_expr(fexpr);

  assert_marshaled_object(fobj, "bzorp syslog-ng", LM_VT_STRING);

  filterx_expr_unref(fexpr);
  filterx_object_unref(fobj);
}

Test(filterx_expr, test_filterx_literal_list_with_inmutable_values)
{
  FilterXExpr *list_expr = NULL;
  FilterXObject *result = NULL;
  GList *values = NULL;
  guint64 len;


  // [42];
  values = g_list_append(values,
                         filterx_literal_element_new(NULL,
                                                     filterx_literal_new(filterx_integer_new(42))));
  values = g_list_append(values,
                         filterx_literal_element_new(NULL,
                                                     filterx_literal_new(filterx_integer_new(43))));
  values = g_list_append(values,
                         filterx_literal_element_new(NULL,
                                                     filterx_literal_new(filterx_integer_new(44))));
  list_expr = filterx_literal_list_new(values);

  // result = [42,43,44];
  result = init_and_eval_expr(list_expr);
  cr_assert(not(zero(ptr, result)));
  cr_assert(filterx_object_truthy(result));
  cr_assert(filterx_object_len(result, &len));
  cr_assert(eq(u64, len, 3));
  _assert_int_value_and_unref(filterx_sequence_get_subscript(result, 0), 42);
  _assert_int_value_and_unref(filterx_sequence_get_subscript(result, 1), 43);
  _assert_int_value_and_unref(filterx_sequence_get_subscript(result, 2), 44);
  filterx_object_unref(result);
  filterx_expr_unref(list_expr);
}

Test(filterx_expr, test_filterx_literal_list_with_embedded_list)
{
  FilterXExpr *list_expr = NULL;
  FilterXObject *result = NULL;
  GList *values = NULL, *inner_values = NULL;
  guint64 len;

  // [[1337]];
  inner_values = g_list_append(NULL,
                               filterx_literal_element_new(NULL,
                                                           filterx_literal_new(filterx_integer_new(1337))));
  values = g_list_append(NULL,
                         filterx_literal_element_new(NULL,
                                                     filterx_literal_list_new(inner_values)));
  list_expr = filterx_literal_list_new(values);

  // result = [[1337]];
  result = init_and_eval_expr(list_expr);
  cr_assert(not(zero(ptr, result)));
  cr_assert(filterx_object_truthy(result));
  cr_assert(filterx_object_len(result, &len));
  cr_assert(eq(u64, len, 1));

  FilterXObject *stored_inner_list = filterx_sequence_get_subscript(result, 0);
  cr_assert(not(zero(ptr, stored_inner_list)));
  cr_assert(filterx_object_is_type(filterx_ref_unwrap_ro(stored_inner_list), &FILTERX_TYPE_NAME(sequence)));
  cr_assert(filterx_object_len(stored_inner_list, &len));
  cr_assert(eq(u64, len, 1));
  _assert_int_value_and_unref(filterx_sequence_get_subscript(stored_inner_list, 0), 1337);
  filterx_object_unref(stored_inner_list);

  filterx_object_unref(result);
  filterx_expr_unref(list_expr);
}

Test(filterx_expr, test_filterx_dict_immutable_values)
{
  FilterXObject *result = NULL;
  guint64 len;

  FilterXObject *foo = filterx_string_new("foo", -1);
  FilterXObject *bar = filterx_string_new("bar", -1);
  FilterXObject *baz = filterx_string_new("baz", -1);

  // result = {"foo": 42, "bar": 43, "baz": 44};
  FilterXExpr *dict_expr = filterx_literal_dict_of(filterx_literal_new(filterx_object_ref(foo)), _int_literal(42),
                                                   filterx_literal_new(filterx_object_ref(bar)), _int_literal(43),
                                                   filterx_literal_new(filterx_object_ref(baz)), _int_literal(44),
                                                   NULL);

  result = init_and_eval_expr(dict_expr);
  cr_assert(not(zero(ptr, result)));
  cr_assert(filterx_object_truthy(result));
  cr_assert(filterx_object_len(result, &len));
  cr_assert(eq(u64, len, 3));
  _assert_int_value_and_unref(filterx_object_get_subscript(result, foo), 42);
  _assert_int_value_and_unref(filterx_object_get_subscript(result, bar), 43);
  _assert_int_value_and_unref(filterx_object_get_subscript(result, baz), 44);
  filterx_object_unref(result);
  filterx_object_unref(baz);
  filterx_object_unref(bar);
  filterx_object_unref(foo);
  filterx_expr_unref(dict_expr);
}

Test(filterx_expr, test_filterx_dict_with_embedded_dict)
{
  FilterXObject *result = NULL;
  guint64 len;

  FilterXObject *foo = filterx_string_new("foo", -1);
  FilterXObject *bar = filterx_string_new("bar", -1);
  FilterXObject *baz = filterx_string_new("baz", -1);

  // inner = {"foo": 1};
  FilterXExpr *inner_dict_expr = filterx_literal_dict_of(filterx_literal_new(filterx_object_ref(foo)), _int_literal(1),
                                                         NULL);

  // result = {"foo": 420, "bar": 1337", "baz": inner};
  FilterXExpr *dict_expr = filterx_literal_dict_of(filterx_literal_new(filterx_object_ref(foo)), _int_literal(420),
                                                   filterx_literal_new(filterx_object_ref(bar)), _int_literal(1337),
                                                   filterx_literal_new(filterx_object_ref(baz)), inner_dict_expr,
                                                   NULL);

  result = init_and_eval_expr(dict_expr);
  cr_assert(not(zero(ptr, result)));
  cr_assert(filterx_object_truthy(result));
  cr_assert(filterx_object_len(result, &len));
  cr_assert(eq(u64, len, 3));
  _assert_int_value_and_unref(filterx_object_get_subscript(result, foo), 420);
  _assert_int_value_and_unref(filterx_object_get_subscript(result, bar), 1337);

  FilterXObject *stored_inner_dict = filterx_object_get_subscript(result, baz);
  cr_assert(not(zero(ptr, stored_inner_dict)));
  cr_assert(filterx_object_is_type(filterx_ref_unwrap_ro(stored_inner_dict), &FILTERX_TYPE_NAME(mapping)));
  cr_assert(filterx_object_len(stored_inner_dict, &len));
  _assert_int_value_and_unref(filterx_object_get_subscript(stored_inner_dict, foo), 1);
  filterx_object_unref(stored_inner_dict);

  filterx_object_unref(result);
  filterx_expr_unref(dict_expr);

  filterx_object_unref(baz);
  filterx_object_unref(bar);
  filterx_object_unref(foo);
}

Test(filterx_expr, test_filterx_assign)
{
  FilterXExpr *result_var = filterx_msg_variable_expr_new("result_var");
  cr_assert(not(zero(ptr, result_var)));

  FilterXExpr *assign = filterx_assign_new(result_var, filterx_literal_new(filterx_string_new("foobar", -1)));

  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new(assign);
  set_libtest_filterx_scope(filterx_scope_new(NULL, l));

  FilterXObject *res = init_and_eval_expr(assign);
  cr_assert(not(zero(ptr, res)));
  cr_assert(filterx_object_is_type(res, &FILTERX_TYPE_NAME(string)));
  cr_assert(eq(str, filterx_string_get_value_as_cstr(res), "foobar"));
  cr_assert(filterx_object_truthy(res));
  cr_assert(assign->ignore_falsy_result);

  cr_assert(not(zero(ptr, result_var)));
  FilterXObject *result_obj = init_and_eval_expr(result_var);
  cr_assert(not(zero(ptr, result_obj)));
  cr_assert(filterx_object_is_type(result_obj, &FILTERX_TYPE_NAME(string)));
  const gchar *result_val = filterx_string_get_value_as_cstr(result_obj);
  cr_assert(eq(str, "foobar", result_val));

  filterx_object_unref(res);
  filterx_expr_unref(assign);
  filterx_object_unref(result_obj);

  filterx_scope_variable_layout_free(l);
}

Test(filterx_expr, test_filterx_failing_plus_assign_keeps_the_variable)
{
  FilterXExpr *var = filterx_msg_variable_expr_new("var");

  /* var = 1; var += "a"; */
  FilterXExpr *assign = filterx_assign_new(filterx_expr_ref(var), _int_literal(1));
  FilterXExpr *plus_assign = filterx_operator_plus_assign_new(filterx_expr_ref(var),
                                                              filterx_literal_new(filterx_string_new("a", -1)));

  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new(assign);
  set_libtest_filterx_scope(filterx_scope_new(NULL, l));

  _assert_int_value_and_unref(init_and_eval_expr(assign), 1);

  cr_assert(zero(ptr, init_and_eval_expr(plus_assign)));
  filterx_eval_clear_errors();

  _assert_int_value_and_unref(init_and_eval_expr(var), 1);

  filterx_expr_unref(plus_assign);
  filterx_expr_unref(assign);
  filterx_expr_unref(var);
  filterx_scope_variable_layout_free(l);
}

/* destructuring assignment, e.g. "(a, b) = expr;" or "[a, b] = expr;" --
 * exercised end-to-end (tuple/list targets, nesting, message-field targets)
 * by tests/light/functional_tests/filterx/test_filterx_destructuring_assignment.py;
 * these unit tests stick to the parts that need direct expr-tree access:
 * a representative happy path plus the two runtime failure branches of
 * _literal_container_assign(). */
Test(filterx_expr, test_filterx_tuple_unpack_assignment)
{
  FilterXExpr *var_a = filterx_msg_variable_expr_new("a");
  FilterXExpr *var_b = filterx_msg_variable_expr_new("b");
  FilterXExpr *var_c = filterx_msg_variable_expr_new("c");

  /* (a, (b, c)) = (1, (2, 3)); -- nesting exercises the same code path
   * recursively, covering both the tuple and list container types in one
   * go since _literal_container_assign() is shared between them. */
  FilterXExpr *lhs = filterx_literal_tuple_of(var_a, filterx_literal_list_of(var_b, var_c, NULL), NULL);
  FilterXExpr *rhs = filterx_literal_tuple_of(_int_literal(1),
                                              filterx_literal_list_of(_int_literal(2), _int_literal(3), NULL), NULL);
  FilterXExpr *assign = filterx_assign_new(lhs, rhs);

  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new(assign);
  set_libtest_filterx_scope(filterx_scope_new(NULL, l));

  FilterXObject *res = init_and_eval_expr(assign);
  cr_assert(not(zero(ptr, res)));
  filterx_object_unref(res);

  _assert_int_value_and_unref(init_and_eval_expr(var_a), 1);
  _assert_int_value_and_unref(init_and_eval_expr(var_b), 2);
  _assert_int_value_and_unref(init_and_eval_expr(var_c), 3);

  filterx_expr_unref(assign);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_expr, test_filterx_tuple_unpack_assignment_element_count_mismatch)
{
  FilterXExpr *lhs = filterx_literal_tuple_of(filterx_msg_variable_expr_new("a"), filterx_msg_variable_expr_new("b"),
                                              NULL);
  FilterXExpr *rhs = filterx_literal_tuple_of(_int_literal(1), _int_literal(2), _int_literal(3), NULL);
  FilterXExpr *assign = filterx_assign_new(lhs, rhs);

  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new(assign);
  set_libtest_filterx_scope(filterx_scope_new(NULL, l));

  FilterXObject *res = init_and_eval_expr(assign);
  cr_assert(zero(ptr, res));
  filterx_eval_clear_errors();

  filterx_expr_unref(assign);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_expr, test_filterx_tuple_unpack_assignment_rejects_non_sequence_rhs)
{
  FilterXExpr *lhs = filterx_literal_tuple_of(filterx_msg_variable_expr_new("a"), filterx_msg_variable_expr_new("b"),
                                              NULL);
  FilterXExpr *rhs = filterx_literal_new(filterx_string_new("xy", -1));
  FilterXExpr *assign = filterx_assign_new(lhs, rhs);

  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new(assign);
  set_libtest_filterx_scope(filterx_scope_new(NULL, l));

  FilterXObject *res = init_and_eval_expr(assign);
  cr_assert(zero(ptr, res));
  filterx_eval_clear_errors();

  filterx_expr_unref(assign);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_expr, test_filterx_setattr)
{
  FilterXObject *dict = filterx_dict_new();
  FilterXExpr *fillable = filterx_object_expr_new(dict);

  FilterXExpr *setattr = filterx_setattr_new(fillable, filterx_string_new("foo", -1),
                                             filterx_literal_new(filterx_string_new("bar", -1)));
  cr_assert(not(zero(ptr, setattr)));

  FilterXObject *res = init_and_eval_expr(setattr);
  cr_assert(not(zero(ptr, res)));
  cr_assert(filterx_object_is_type(res, &FILTERX_TYPE_NAME(string)));
  cr_assert(eq(str, filterx_string_get_value_as_cstr(res), "bar"));
  cr_assert(filterx_object_truthy(res));
  cr_assert(setattr->ignore_falsy_result);
  filterx_object_unref(res);

  assert_object_json_equals(dict, "{\"foo\":\"bar\"}");

  filterx_expr_unref(setattr);
}

static void
_assign_dict(FilterXExpr *var, const gchar *json)
{
  FilterXObject *dict = filterx_object_from_json(json, -1, NULL);

  cr_assert(filterx_expr_assign(var, &dict));
  filterx_object_unref(dict);
}

Test(filterx_expr, test_filterx_getattr_with_a_stale_lookup_hint)
{
  FilterXExpr *var = filterx_msg_variable_expr_new("var");
  FilterXExpr *getattr = filterx_getattr_new(filterx_expr_ref(var), filterx_string_new("foo", -1));

  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new(getattr);
  set_libtest_filterx_scope(filterx_scope_new(NULL, l));

  _assign_dict(var, "{\"foo\": 1, \"bar\": 2}");
  _assert_int_value_and_unref(init_and_eval_expr(getattr), 1);

  _assign_dict(var, "{\"bar\": 3, \"foo\": 4}");
  _assert_int_value_and_unref(init_and_eval_expr(getattr), 4);

  _assign_dict(var, "{\"bar\": 5, \"baz\": 6}");
  cr_assert(zero(ptr, init_and_eval_expr(getattr)));
  cr_assert(eq(int, filterx_eval_get_error_count(), 1));
  cr_assert(eq(str, filterx_eval_get_error(0), "Failed to get-attribute from object: Failed to evaluate key"));
  filterx_eval_clear_errors();

  _assign_dict(var, "{\"foo\": 7}");
  _assert_int_value_and_unref(init_and_eval_expr(getattr), 7);

  filterx_expr_unref(getattr);
  filterx_expr_unref(var);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_expr, test_filterx_set_subscript)
{
  FilterXObject *dict = filterx_dict_new();
  FilterXExpr *fillable = filterx_object_expr_new(dict);

  FilterXExpr *setattr = filterx_set_subscript_new(fillable,
                                                   filterx_literal_new(filterx_string_new("foo", -1)),
                                                   filterx_literal_new(filterx_string_new("bar", -1)));
  cr_assert(not(zero(ptr, setattr)));

  FilterXObject *res = init_and_eval_expr(setattr);
  cr_assert(not(zero(ptr, res)));
  cr_assert(filterx_object_is_type(res, &FILTERX_TYPE_NAME(string)));
  cr_assert(eq(str, filterx_string_get_value_as_cstr(res), "bar"));
  cr_assert(filterx_object_truthy(res));
  cr_assert(setattr->ignore_falsy_result);
  filterx_object_unref(res);

  assert_object_json_equals(dict, "{\"foo\":\"bar\"}");

  filterx_expr_unref(setattr);
}

Test(filterx_expr, test_filterx_setattr_leaves_a_literal_dict_intact)
{
  FilterXExpr *literal = filterx_literal_new(filterx_dict_new());
  FilterXExpr *setattr = filterx_setattr_new(filterx_expr_ref(literal), filterx_string_new("foo", -1),
                                             filterx_literal_new(filterx_string_new("bar", -1)));

  FilterXObject *res = init_and_eval_expr(setattr);
  cr_assert(not(zero(ptr, res)));
  filterx_object_unref(res);

  FilterXObject *dict = filterx_literal_get_value(literal);
  assert_object_json_equals(dict, "{}");
  filterx_object_unref(dict);

  filterx_expr_unref(setattr);
  filterx_expr_unref(literal);
}

Test(filterx_expr, test_filterx_set_subscript_leaves_a_literal_list_intact)
{
  FilterXExpr *literal = filterx_literal_new(filterx_list_new());
  FilterXExpr *append = filterx_set_subscript_new(filterx_expr_ref(literal), NULL,
                                                  filterx_literal_new(filterx_string_new("bar", -1)));

  FilterXObject *res = init_and_eval_expr(append);
  cr_assert(not(zero(ptr, res)));
  filterx_object_unref(res);

  FilterXObject *list = filterx_literal_get_value(literal);
  assert_object_json_equals(list, "[]");
  filterx_object_unref(list);

  filterx_expr_unref(append);
  filterx_expr_unref(literal);
}

Test(filterx_expr, test_filterx_setattr_leaves_the_cached_json_file_intact)
{
  gchar *path = NULL;
  gint fd = g_file_open_tmp("cache-json-file-XXXXXX.json", &path, NULL);
  cr_assert(fd >= 0);
  close(fd);
  cr_assert(g_file_set_contents(path, "{\"a\":\"a\",\"c\":{\"ca\":\"ca\"}}", -1, NULL));

  GError *error = NULL;
  GList *args = g_list_append(NULL, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new(path, -1))));
  FilterXExpr *cache = filterx_function_cache_json_file_new(filterx_function_args_new(args, &error), &error);
  cr_assert_null(error);

  FilterXExpr *setattr = filterx_setattr_new(filterx_expr_ref(cache), filterx_string_new("a", -1),
                                             filterx_literal_new(filterx_string_new("changed", -1)));
  FilterXObject *res = init_and_eval_expr(setattr);
  cr_assert(not(zero(ptr, res)));
  filterx_object_unref(res);

  FilterXExpr *child = filterx_getattr_new(filterx_expr_ref(cache), filterx_string_new("c", -1));
  FilterXExpr *child_setattr = filterx_setattr_new(child, filterx_string_new("ca", -1),
                                                   filterx_literal_new(filterx_string_new("changed", -1)));
  res = init_and_eval_expr(child_setattr);
  cr_assert(not(zero(ptr, res)));
  filterx_object_unref(res);

  FilterXObject *json = init_and_eval_expr(cache);
  assert_object_json_equals(json, "{\"a\":\"a\",\"c\":{\"ca\":\"ca\"}}");
  filterx_object_unref(json);

  filterx_expr_unref(child_setattr);
  filterx_expr_unref(setattr);
  filterx_expr_unref(cache);
  g_unlink(path);
  g_free(path);
}

static void
_assert_fails_only_at_eval(FilterXExpr *expr)
{
  expr = filterx_expr_optimize(expr);
  cr_assert(not(filterx_expr_is_literal(expr)));
  cr_assert(eq(int, filterx_eval_get_error_count(), 0));

  cr_assert(zero(ptr, init_and_eval_expr(expr)));
  cr_assert(eq(int, filterx_eval_get_error_count(), 1));

  filterx_eval_clear_errors();
  filterx_expr_unref(expr);
}

Test(filterx_expr, literal_expr_that_cannot_be_folded_fails_only_at_eval)
{
  _assert_fails_only_at_eval(filterx_operator_division_new(_int_literal(1), _int_literal(0)));

  _assert_fails_only_at_eval(filterx_membership_in_new(filterx_literal_new(filterx_list_new()),
                                                       filterx_literal_new(filterx_dict_new())));

  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, _int_literal(5)));
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new("foo", -1))));
  GError *error = NULL;
  FilterXExpr *includes = filterx_function_includes_new(filterx_function_args_new(args, NULL), &error);
  cr_assert(zero(ptr, error));
  _assert_fails_only_at_eval(includes);
}

static void
setup(void)
{
  app_startup();
  init_template_tests();
  init_libtest_filterx();
}

static void
teardown(void)
{
  deinit_libtest_filterx();
  scratch_buffers_explicit_gc();
  deinit_template_tests();
  app_shutdown();
}

TestSuite(filterx_expr, .init = setup, .fini = teardown);
