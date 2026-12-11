/*
 * Copyright (c) 2023 Axoflow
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

#include <criterion/criterion.h>
#include <criterion/new/assert.h>
#include "libtest/filterx-lib.h"

#include "filterx/expr-regexp-search.h"
#include "filterx/expr-literal.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/filterx-mapping.h"
#include "filterx/filterx-sequence.h"
#include "filterx/object-null.h"
#include "apphook.h"
#include "scratch-buffers.h"
#include "compat/pcre.h"

static void
_parse_search_flags(GList *args, FLAGSET flags)
{
  FUNC_FLAGS_ITER(FilterXRegexpSearchFlags,
  {
    if (check_flag(flags, enum_elt))
      {
        const gchar *flag_name = FilterXRegexpSearchFlags_NAMES[enum_elt];
        args = g_list_append(args, filterx_function_arg_new(flag_name, filterx_literal_new(filterx_boolean_new(TRUE))));
      }
  })
}

static FilterXObject *
_search(const gchar *lhs, const gchar *pattern, FLAGSET flags)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_object_expr_new(filterx_string_new(lhs, -1))));
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new(pattern, -1))));
  _parse_search_flags(args, flags);

  FilterXExpr *expr = filterx_function_regexp_search_new(filterx_function_args_new(args, NULL), NULL);

  expr = filterx_expr_optimize(expr);
  cr_assert(filterx_expr_init(expr, configuration));

  FilterXObject *result_obj = filterx_expr_eval(expr);
  cr_assert(not(zero(ptr, result_obj)));
  cr_assert(filterx_object_truthy(result_obj));

  filterx_expr_deinit(expr, configuration);
  filterx_expr_unref(expr);

  return result_obj;
}

static void
_assert_search_init_error(const gchar *lhs, const gchar *pattern)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_object_expr_new(filterx_string_new(lhs, -1))));
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new(pattern, -1))));

  GError *arg_err = NULL;
  GError *func_err = NULL;
  FilterXExpr *expr = filterx_function_regexp_search_new(filterx_function_args_new(args, &arg_err), &func_err);
  cr_assert(zero(ptr, arg_err));
  cr_assert(zero(ptr, func_err));

  expr = filterx_expr_optimize(expr);
  cr_assert(not(filterx_expr_init(expr, configuration)));

  filterx_expr_unref(expr);
}

static void
_assert_len(FilterXObject *obj, guint64 expected_len)
{
  guint64 len;
  cr_assert(filterx_object_len(obj, &len));
  cr_assert(eq(u64, len, expected_len), "len mismatch. expected: %" G_GUINT64_FORMAT " actual: %" G_GUINT64_FORMAT,
            expected_len, len);
}

static void
_assert_list_elem(FilterXObject *list, gint64 index, const gchar *expected_value)
{
  FilterXObject *elem = filterx_sequence_get_subscript(list, index);
  cr_assert(not(zero(ptr, elem)));

  const gchar *value = filterx_string_get_value_as_cstr(elem);
  cr_assert(eq(str, value, expected_value));

  filterx_object_unref(elem);
}

static void
_assert_dict_elem(FilterXObject *list, const gchar *key, const gchar *expected_value)
{
  FilterXObject *key_obj = filterx_string_new(key, -1);
  FilterXObject *elem = filterx_object_get_subscript(list, key_obj);
  cr_assert(not(zero(ptr, elem)));

  const gchar *value = filterx_string_get_value_as_cstr(elem);
  cr_assert(eq(str, value, expected_value));

  filterx_object_unref(key_obj);
  filterx_object_unref(elem);
}

Test(filterx_expr_regexp_search, unnamed)
{
  FilterXObject *result = _search("foobarbaz", "(foo)(bar)(baz)", 0);
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 3);
  _assert_dict_elem(result, "1", "foo");
  _assert_dict_elem(result, "2", "bar");
  _assert_dict_elem(result, "3", "baz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, unnamed_grp_zero)
{
  FilterXObject *result = _search("foobarbaz", "(foo)(bar)(baz)", FLAG_VAL(FILTERX_REGEXP_SEARCH_KEEP_GRP_ZERO));
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 4);
  _assert_dict_elem(result, "0", "foobarbaz");
  _assert_dict_elem(result, "1", "foo");
  _assert_dict_elem(result, "2", "bar");
  _assert_dict_elem(result, "3", "baz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, unnamed_grp_zero_list_mode)
{
  FilterXObject *result = _search("foobarbaz", "(foo)(bar)(baz)",
                                  FLAG_VAL(FILTERX_REGEXP_SEARCH_KEEP_GRP_ZERO) | FLAG_VAL(FILTERX_REGEXP_SEARCH_LIST_MODE));
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(sequence)));
  _assert_len(result, 4);
  _assert_list_elem(result, 0, "foobarbaz");
  _assert_list_elem(result, 1, "foo");
  _assert_list_elem(result, 2, "bar");
  _assert_list_elem(result, 3, "baz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, named)
{
  FilterXObject *result = _search("foobarbaz", "(?<first>foo)(?<second>bar)(?<third>baz)", 0);
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 3);
  _assert_dict_elem(result, "first", "foo");
  _assert_dict_elem(result, "second", "bar");
  _assert_dict_elem(result, "third", "baz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, named_group_numbered_above_127)
{
  static const guint group_numbers[] = { 127, 128, 255 };

  for (gsize i = 0; i < G_N_ELEMENTS(group_numbers); i++)
    {
      guint target_group = group_numbers[i];

      GString *pattern = g_string_new("^");
      GString *input = g_string_new(NULL);
      for (guint g = 1; g < target_group; g++)
        {
          g_string_append(pattern, "(.)");
          g_string_append_c(input, 'a');
        }
      g_string_append(pattern, "(?<target>.)");
      g_string_append_c(input, 'X');

      FilterXObject *result = _search(input->str, pattern->str, 0);
      cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
      _assert_len(result, target_group);
      _assert_dict_elem(result, "1", "a");
      _assert_dict_elem(result, "target", "X");
      filterx_object_unref(result);

      g_string_free(pattern, TRUE);
      g_string_free(input, TRUE);
    }
}

Test(filterx_expr_regexp_search, named_grp_zero)
{
  FilterXObject *result = _search("foobarbaz", "(?<first>foo)(?<second>bar)(?<third>baz)",
                                  FLAG_VAL(FILTERX_REGEXP_SEARCH_KEEP_GRP_ZERO));
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 4);
  _assert_dict_elem(result, "0", "foobarbaz");
  _assert_dict_elem(result, "first", "foo");
  _assert_dict_elem(result, "second", "bar");
  _assert_dict_elem(result, "third", "baz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, named_grp_zero_list_mode)
{
  FilterXObject *result = _search("foobarbaz", "(?<first>foo)(?<second>bar)(?<third>baz)",
                                  FLAG_VAL(FILTERX_REGEXP_SEARCH_KEEP_GRP_ZERO) | FLAG_VAL(FILTERX_REGEXP_SEARCH_LIST_MODE));
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(sequence)));
  _assert_len(result, 4);
  _assert_list_elem(result, 0, "foobarbaz");
  _assert_list_elem(result, 1, "foo");
  _assert_list_elem(result, 2, "bar");
  _assert_list_elem(result, 3, "baz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, optional_group_list_mode)
{
  FilterXObject *result = _search("bar", "(foo)?(bar)?", FLAG_VAL(FILTERX_REGEXP_SEARCH_LIST_MODE));

  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(sequence)));
  _assert_len(result, 2);

  cr_assert(eq(ptr, filterx_sequence_get_subscript(result, 0), filterx_null_new()));
  _assert_list_elem(result, 1, "bar");

  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, optional_group_dict_mode)
{
  FilterXObject *result = _search("bar", "(?<f>foo)?(?<b>bar)?", 0);

  _assert_dict_elem(result, "b", "bar");

  FilterXObject *key = filterx_string_new("f", -1);
  cr_assert(not(filterx_object_is_key_set(result, key)));
  filterx_object_unref(key);

  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, mixed)
{
  FilterXObject *result = _search("foobarbaz", "(?<first>foo)(bar)(?<third>baz)", 0);
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 3);
  _assert_dict_elem(result, "first", "foo");
  _assert_dict_elem(result, "2", "bar");
  _assert_dict_elem(result, "third", "baz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, unnamed_no_match)
{
  FilterXObject *result = _search("foobarbaz", "(almafa)", 0);
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 0);
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, named_no_match)
{
  FilterXObject *result = _search("foobarbaz", "(?<first>almafa)", 0);
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 0);
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, retain_group_zero_if_sole)
{
  FilterXObject *result = _search("foobarbaz", "foobarbaz", 0);
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(mapping)));
  _assert_len(result, 1);
  _assert_dict_elem(result, "0", "foobarbaz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, retain_group_zero_if_sole_list_mode)
{
  FilterXObject *result = _search("foobarbaz", "foobarbaz", FLAG_VAL(FILTERX_REGEXP_SEARCH_LIST_MODE));
  cr_assert(filterx_object_is_type_or_ref(result, &FILTERX_TYPE_NAME(sequence)));
  _assert_len(result, 1);
  _assert_list_elem(result, 0, "foobarbaz");
  filterx_object_unref(result);
}

Test(filterx_expr_regexp_search, init_error)
{
  _assert_search_init_error("foobarbaz", "(");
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

TestSuite(filterx_expr_regexp_search, .init = setup, .fini = teardown);
