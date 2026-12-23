/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Attila Szakacs <attila.szakacs@axoflow.com>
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

#include "filterx/func-str.h"
#include "filterx/object-string.h"
#include "filterx/expr-function.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-literal-container.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-sequence.h"
#include "filterx/object-list.h"
#include "filterx/object-primitive.h"

#include "apphook.h"
#include "scratch-buffers.h"

typedef FilterXExpr *(*FilterXAffixCtor)(FilterXFunctionArgs *args, GError **error);

static FilterXExpr *
_create_optimized_affix_expr_from_exprs(FilterXAffixCtor ctor, FilterXExpr *haystack, FilterXExpr *needle)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, haystack));
  args = g_list_append(args, filterx_function_arg_new(NULL, needle));

  GError *error = NULL;
  FilterXExpr *fn = ctor(filterx_function_args_new(args, NULL), &error);
  cr_assert(zero(ptr, error));

  return filterx_expr_optimize(fn);
}

static FilterXExpr *
_create_optimized_affix_expr(FilterXAffixCtor ctor, const gchar *haystack, FilterXExpr *needle)
{
  return _create_optimized_affix_expr_from_exprs(ctor, filterx_literal_new(filterx_string_new(haystack, -1)), needle);
}

static void
_assert_affix_not_folded(FilterXAffixCtor ctor, const gchar *haystack, FilterXExpr *needle, const gchar *expected)
{
  FilterXExpr *fn = _create_optimized_affix_expr(ctor, haystack, needle);
  cr_assert(not(filterx_expr_is_literal(fn)), "a non-literal needle must not be folded at optimize time");

  FilterXObject *res = init_and_eval_expr(fn);
  cr_assert(not(zero(ptr, res)));
  assert_object_repr_equals(res, expected);

  filterx_object_unref(res);
  filterx_expr_unref(fn);
}

static FilterXExpr *
_non_literal_string(const gchar *needle)
{
  return filterx_object_expr_new(filterx_string_new(needle, -1));
}

Test(filterx_func_affix, includes_with_non_literal_string)
{
  _assert_affix_not_folded(filterx_function_includes_new, ",abort,deny,", _non_literal_string(",deny,"), "true");
  _assert_affix_not_folded(filterx_function_includes_new, ",abort,deny,", _non_literal_string(",allow,"), "false");
}

Test(filterx_func_affix, startswith_with_non_literal_string)
{
  _assert_affix_not_folded(filterx_function_startswith_new, "foobar", _non_literal_string("foo"), "true");
  _assert_affix_not_folded(filterx_function_startswith_new, "foobar", _non_literal_string("bar"), "false");
}

Test(filterx_func_affix, endswith_with_non_literal_string)
{
  _assert_affix_not_folded(filterx_function_endswith_new, "foobar", _non_literal_string("bar"), "true");
  _assert_affix_not_folded(filterx_function_endswith_new, "foobar", _non_literal_string("foo"), "false");
}

Test(filterx_func_affix, includes_with_non_literal_needle_in_literal_list)
{
  _assert_affix_not_folded(filterx_function_includes_new, ",abort,deny,",
                           filterx_literal_list_of(filterx_literal_new(filterx_string_new(",allow,", -1)),
                                                   _non_literal_string(",deny,"), NULL), "true");
}

/* the optimizer folds a list literal of literals into a literal holding a list object */
static FilterXExpr *
_literal_list_needle(const gchar *first, const gchar *second)
{
  return filterx_literal_list_of(filterx_literal_new(filterx_string_new(first, -1)),
                                 filterx_literal_new(filterx_string_new(second, -1)), NULL);
}

static void
_assert_list_needle_leaves_no_error(FilterXAffixCtor ctor, const gchar *haystack, FilterXExpr *needle,
                                    const gchar *expected)
{
  FilterXExpr *fn = _create_optimized_affix_expr_from_exprs(ctor, _non_literal_string(haystack), needle);
  cr_assert(eq(int, filterx_eval_get_error_count(), 0), "optimizing a list needle must not leave an error behind");

  FilterXObject *res = init_and_eval_expr(fn);
  cr_assert(not(zero(ptr, res)));
  assert_object_repr_equals(res, expected);
  cr_assert(eq(int, filterx_eval_get_error_count(), 0), "matching a list needle must not leave an error behind");

  filterx_object_unref(res);
  filterx_expr_unref(fn);
}

Test(filterx_func_affix, includes_with_literal_list_needle)
{
  _assert_list_needle_leaves_no_error(filterx_function_includes_new, ",abort,deny,",
                                      _literal_list_needle(",allow,", ",deny,"), "true");
  _assert_list_needle_leaves_no_error(filterx_function_includes_new, ",abort,deny,",
                                      _literal_list_needle(",allow,", ",pass,"), "false");
}

Test(filterx_func_affix, startswith_and_endswith_with_literal_list_needle)
{
  _assert_list_needle_leaves_no_error(filterx_function_startswith_new, "foobar", _literal_list_needle("bar", "foo"),
                                      "true");
  _assert_list_needle_leaves_no_error(filterx_function_endswith_new, "foobar", _literal_list_needle("foo", "bar"),
                                      "true");
}

Test(filterx_func_affix, includes_with_non_literal_list_needle)
{
  FilterXObject *list = filterx_list_new();
  const gchar *needles[] = { ",allow,", ",deny," };
  for (gsize i = 0; i < G_N_ELEMENTS(needles); i++)
    {
      FilterXObject *needle = filterx_string_new(needles[i], -1);
      cr_assert(filterx_sequence_append(list, &needle));
      filterx_object_unref(needle);
    }

  _assert_list_needle_leaves_no_error(filterx_function_includes_new, ",abort,deny,", filterx_object_expr_new(list),
                                      "true");
}

Test(filterx_func_affix, literal_haystack_and_literal_list_needle_is_folded)
{
  FilterXExpr *fn = _create_optimized_affix_expr(filterx_function_includes_new, ",abort,deny,",
                                                 _literal_list_needle(",allow,", ",deny,"));
  cr_assert(filterx_expr_is_literal(fn));
  cr_assert(eq(int, filterx_eval_get_error_count(), 0));

  FilterXObject *res = init_and_eval_expr(fn);
  cr_assert(not(zero(ptr, res)));
  assert_object_repr_equals(res, "true");

  filterx_object_unref(res);
  filterx_expr_unref(fn);
}

Test(filterx_func_affix, literal_list_needle_is_folded_with_ignorecase)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new("fooBAR", -1))));
  args = g_list_append(args, filterx_function_arg_new(NULL, _literal_list_needle("qux", "bar")));
  args = g_list_append(args, filterx_function_arg_new("ignorecase", filterx_literal_new(filterx_boolean_new(TRUE))));

  GError *error = NULL;
  FilterXExpr *fn = filterx_function_includes_new(filterx_function_args_new(args, NULL), &error);
  cr_assert(zero(ptr, error));
  cr_assert(not(zero(ptr, fn)));

  fn = filterx_expr_optimize(fn);
  cr_assert(filterx_expr_is_literal(fn));

  FilterXObject *res = init_and_eval_expr(fn);
  cr_assert(not(zero(ptr, res)));
  assert_object_repr_equals(res, "true");

  filterx_object_unref(res);
  filterx_expr_unref(fn);
}

Test(filterx_func_affix, literal_list_needle_with_non_string_element_fails_only_at_eval)
{
  FilterXExpr *needle = filterx_literal_list_of(filterx_literal_new(filterx_string_new(",allow,", -1)),
                                                filterx_literal_new(filterx_integer_new(5)), NULL);
  FilterXExpr *fn = _create_optimized_affix_expr_from_exprs(filterx_function_includes_new,
                                                            _non_literal_string(",abort,deny,"), needle);
  cr_assert(eq(int, filterx_eval_get_error_count(), 0));

  cr_assert(zero(ptr, init_and_eval_expr(fn)));
  cr_assert(gt(int, filterx_eval_get_error_count(), 0));

  filterx_expr_unref(fn);
}

Test(filterx_func_affix, literal_haystack_and_needle_is_folded)
{
  FilterXExpr *fn = _create_optimized_affix_expr(filterx_function_includes_new, ",abort,deny,",
                                                 filterx_literal_new(filterx_string_new(",deny,", -1)));
  cr_assert(filterx_expr_is_literal(fn));

  FilterXObject *res = init_and_eval_expr(fn);
  cr_assert(not(zero(ptr, res)));
  assert_object_repr_equals(res, "true");

  filterx_object_unref(res);
  filterx_expr_unref(fn);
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
  app_shutdown();
}

TestSuite(filterx_func_affix, .init = setup, .fini = teardown);
