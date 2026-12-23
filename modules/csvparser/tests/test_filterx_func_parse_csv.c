/*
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
 */

#include <criterion/criterion.h>
#include <criterion/new/assert.h>
#include "libtest/filterx-lib.h"

#include "apphook.h"
#include "scratch-buffers.h"

#include "filterx/object-string.h"
#include "filterx/object-null.h"
#include "filterx/expr-literal.h"
#include "filterx/object-list.h"
#include "filterx/object-dict.h"
#include "filterx-func-parse-csv.h"
#include "filterx/filterx-sequence.h"
#include "scanner/csv-scanner/csv-scanner.h"
#include "filterx/object-primitive.h"
#include "filterx/object-extractor.h"

static FilterXObject *
_generate_string_list(const gchar *elts, ...)
{
  FilterXObject *result = filterx_list_new();

  va_list args;
  va_start(args, elts);

  const gchar *elt = elts;
  while (elt != NULL)
    {
      FilterXObject *str = filterx_string_new(elt, -1);
      cr_assert(filterx_sequence_append(result, &str));
      filterx_object_unref(str);
      elt = va_arg(args, const gchar *);
    }

  va_end(args);
  va_start(args, elts);

  return result;
}

Test(filterx_func_parse_csv, test_helper_generate_string_list_empty)
{
  FilterXObject *col_names = _generate_string_list(NULL);
  cr_assert(not(zero(ptr, col_names)));

  GString *repr = scratch_buffers_alloc();
  LogMessageValueType lmvt;

  cr_assert(filterx_object_marshal(col_names, repr, &lmvt));
  cr_assert(eq(str, repr->str, ""));
  filterx_object_unref(col_names);
}

Test(filterx_func_parse_csv, test_helper_generate_string_list)
{
  FilterXObject *col_names = _generate_string_list("1st", NULL);
  cr_assert(not(zero(ptr, col_names)));

  GString *repr = scratch_buffers_alloc();
  LogMessageValueType lmvt;

  cr_assert(filterx_object_marshal(col_names, repr, &lmvt));
  cr_assert(eq(str, repr->str, "1st"));
  filterx_object_unref(col_names);
}

Test(filterx_func_parse_csv, test_helper_generate_string_list_multiple_elts)
{
  FilterXObject *col_names = _generate_string_list("1st", "2nd", "3rd", NULL);
  cr_assert(not(zero(ptr, col_names)));

  GString *repr = scratch_buffers_alloc();
  LogMessageValueType lmvt;

  cr_assert(filterx_object_marshal(col_names, repr, &lmvt));
  cr_assert(eq(str, repr->str, "1st,2nd,3rd"));
  filterx_object_unref(col_names);
}

Test(filterx_func_parse_csv, test_empty_args_error)
{
  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(NULL, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, func));
  cr_assert(not(zero(ptr, err)));
  cr_assert(not(zero(ptr, strstr(err->message, FILTERX_FUNC_PARSE_CSV_USAGE))));
  g_error_free(err);
}


Test(filterx_func_parse_csv, test_skipped_opts_causes_default_behaviour)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("foo,bar,baz,tik,tak,toe", -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "foo,bar,baz,tik,tak,toe"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_set_optional_first_argument_column_names)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new("foo,bar,baz", -1))));
  FilterXObject *col_names = _generate_string_list("1st", "2nd", "3rd", NULL);
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS,
                                                      filterx_literal_new(col_names)));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(dict)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "{\"1st\":\"foo\",\"2nd\":\"bar\",\"3rd\":\"baz\"}"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_column_names_sets_expected_column_size_additional_columns_dropped)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("foo,bar,baz,more,columns,we,did,not,expect", -1))));
  FilterXObject *col_names = _generate_string_list("1st", "2nd", "3rd", NULL); // sets expected column size 3
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS,
                                                      filterx_literal_new(col_names)));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(dict)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "{\"1st\":\"foo\",\"2nd\":\"bar\",\"3rd\":\"baz\"}"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_delimiters)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("foo bar+baz;tik|tak:toe", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(" +;", -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "foo,bar,baz,tik|tak:toe"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_dialect)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("\"PTHREAD \\\"support initialized\"", -1))));
  args = g_list_append(args, filterx_function_arg_new("dialect",
                                                      filterx_literal_new(filterx_string_new("escape-backslash", -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "'PTHREAD \"support initialized'"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_flag_greedy)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("foo,bar,baz,tik,tak,toe", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS,
                                                      filterx_literal_new(_generate_string_list("1st", "2nd",
                                                        "3rd", "rest", NULL)))); // columns
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_GREEDY,
                                                      filterx_literal_new(filterx_boolean_new(TRUE)))); // greedy

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(dict)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "{\"1st\":\"foo\",\"2nd\":\"bar\",\"3rd\":\"baz\",\"rest\":\"tik,tak,toe\"}"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_flag_non_greedy)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("foo,bar,baz,tik,tak,toe", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS,
                                                      filterx_literal_new(_generate_string_list("1st", "2nd",
                                                        "3rd", "rest", NULL)))); // columns
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_GREEDY,
                                                      filterx_literal_new(filterx_boolean_new(FALSE)))); // greedy

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(dict)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "{\"1st\":\"foo\",\"2nd\":\"bar\",\"3rd\":\"baz\",\"rest\":\"tik\"}"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_flag_strip_whitespace)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("  foo ,    bar  , baz   ,    tik tak toe", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(",",
                                                        -1)))); // delimiter
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRIP_WHITESPACES,
                                                      filterx_literal_new(filterx_boolean_new(TRUE)))); // strip_whitespace

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "foo,bar,baz,\"tik tak toe\""));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_flag_not_to_strip_whitespace)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("  foo ,    bar  , baz   ,    tik tak toe", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(",",
                                                        -1)))); // delimiter
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRIP_WHITESPACES,
                                                      filterx_literal_new(filterx_boolean_new(FALSE)))); // strip_whitespace

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "\"  foo \",\"    bar  \",\" baz   \",\"    tik tak toe\""));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_string_delimiters)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("testingfoostringbardelimitersbazthisfooway", -1))));
  FilterXObject *string_delimiters = _generate_string_list("foo", "bar", "baz", NULL);
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRING_DELIMITERS,
                                                      filterx_literal_new(string_delimiters)));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "testing,string,delimiters,this,way"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_string_delimiters_and_delimiters)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("testing;delimiterfoochaos,withbarthis.longbazstring", -1))));
  FilterXObject *string_delimiters = _generate_string_list("foo", "bar", "baz", NULL);
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRING_DELIMITERS,
                                                      filterx_literal_new(string_delimiters)));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(".,;", -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  GString *repr = scratch_buffers_alloc();

  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));

  cr_assert(eq(str, repr->str, "testing,delimiter,chaos,with,this,long,string"));
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_delimiter_default_unset_when_string_delimiters_set)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("testfoobar,baz", -1))));
  FilterXObject *string_delimiters = _generate_string_list("foo", NULL);
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRING_DELIMITERS,
                                                      filterx_literal_new(string_delimiters)));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new("", -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);

  cr_assert(not(zero(ptr, obj)));
  cr_assert(filterx_object_is_type_or_ref(obj, &FILTERX_TYPE_NAME(sequence)));

  FilterXObject *elt = filterx_sequence_get_subscript(obj, 1);

  GString *repr = scratch_buffers_alloc();
  cr_assert(filterx_object_str(elt, repr));

  cr_assert(eq(str, repr->str, "bar,baz"));
  filterx_object_unref(elt);
  filterx_expr_unref(func);
  filterx_object_unref(obj);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_optional_argument_delimiter_unable_to_set_with_empty_string_delimiters)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_string_new("testfoobar,baz", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new("", -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(not(zero(ptr, err)));
  cr_assert(ne(str, err->message, FILTERX_FUNC_PARSE_ERR_EMPTY_DELIMITER));

  filterx_expr_unref(func);
  g_error_free(err);
}

Test(filterx_func_parse_csv, test_empty_columns)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new("foo;bar", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS,
                                                      filterx_literal_new(filterx_list_new())));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(";", -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, args_err));
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);
  cr_assert(not(zero(ptr, obj)));

  GString *repr = scratch_buffers_alloc();
  cr_assert(filterx_object_repr(obj, repr));
  cr_assert(eq(str, repr->str, "{}"));

  filterx_expr_unref(func);
  filterx_object_unref(obj);
}

static FilterXObject *
_eval_parse_csv_greedy(const gchar *input, FilterXObject *col_names, gboolean greedy)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new(input, -1))));
  if (col_names)
    args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS,
                                                        filterx_literal_new(col_names)));
  if (greedy)
    args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_PARSE_CSV_ARG_NAME_GREEDY,
                                                        filterx_literal_new(filterx_boolean_new(TRUE))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);

  FilterXObject *obj = init_and_eval_expr(func);
  cr_assert_not_null(obj);
  filterx_expr_unref(func);
  return obj;
}

static FilterXObject *
_eval_parse_csv(const gchar *input, FilterXObject *col_names)
{
  return _eval_parse_csv_greedy(input, col_names, FALSE);
}

static void
_assert_marshals_to(FilterXObject *obj, const gchar *input, const gchar *expected_json)
{
  GString *repr = scratch_buffers_alloc();
  LogMessageValueType lmvt;
  cr_assert(filterx_object_marshal(obj, repr, &lmvt));
  cr_assert_str_eq(repr->str, expected_json, "input: %s", input);
  filterx_object_unref(obj);
}

static void
_assert_parse_csv_columns(const gchar *input, FilterXObject *col_names, const gchar *expected_json)
{
  _assert_marshals_to(_eval_parse_csv(input, col_names), input, expected_json);
}

static void
_assert_parse_csv_list(const gchar *input, const gchar **expected, gsize expected_len)
{
  FilterXObject *obj = _eval_parse_csv(input, NULL);

  guint64 len;
  cr_assert(filterx_object_len(obj, &len));
  cr_assert_eq(len, expected_len, "input: %s", input);
  for (gsize i = 0; i < expected_len; i++)
    {
      FilterXObject *elt = filterx_sequence_get_subscript(obj, i);
      const gchar *value;
      gsize value_len;
      cr_assert(filterx_object_extract_string_ref(elt, &value, &value_len));
      cr_assert_eq(value_len, strlen(expected[i]), "input: %s, index: %" G_GSIZE_FORMAT, input, i);
      cr_assert(memcmp(value, expected[i], value_len) == 0, "input: %s, index: %" G_GSIZE_FORMAT, input, i);
      filterx_object_unref(elt);
    }
  filterx_object_unref(obj);
}

Test(filterx_func_parse_csv, test_empty_values_and_trailing_delimiter)
{
  _assert_parse_csv_columns("a,,b,", _generate_string_list("1", "2", "3", "4", "5", NULL),
                            "{\"1\":\"a\",\"2\":\"\",\"3\":\"b\"}");
  _assert_parse_csv_columns(",", _generate_string_list("1", "2", NULL), "{\"1\":\"\"}");
}

Test(filterx_func_parse_csv, test_fewer_and_more_values_than_columns)
{
  _assert_parse_csv_columns("a,b", _generate_string_list("1", "2", "3", "4", NULL), "{\"1\":\"a\",\"2\":\"b\"}");
  _assert_parse_csv_columns("a,b,c,d", _generate_string_list("1", "2", NULL), "{\"1\":\"a\",\"2\":\"b\"}");
}

Test(filterx_func_parse_csv, test_quote_characters_in_the_input)
{
  /* a value starting with a quote is quoted, a quote inside a value is literal */
  _assert_parse_csv_columns("a,\"b,c\",d'e", _generate_string_list("1", "2", "3", NULL),
                            "{\"1\":\"a\",\"2\":\"b,c\",\"3\":\"d'e\"}");
  _assert_parse_csv_columns("a,'b,c'", _generate_string_list("1", "2", NULL),
                            "{\"1\":\"a\",\"2\":\"b,c\"}");
  /* values after a quoted one */
  _assert_parse_csv_columns("a,\"b,c\",d,,e,f", _generate_string_list("1", "2", "3", "4", "5", NULL),
                            "{\"1\":\"a\",\"2\":\"b,c\",\"3\":\"d\",\"4\":\"\",\"5\":\"e\"}");
  _assert_parse_csv_columns("\"a\",b", _generate_string_list("1", "2", NULL),
                            "{\"1\":\"a\",\"2\":\"b\"}");
}

Test(filterx_func_parse_csv, test_greedy_last_column_of_an_empty_input)
{
  _assert_marshals_to(_eval_parse_csv_greedy("", _generate_string_list("1st", NULL), TRUE), "", "{\"1st\":\"\"}");
}

Test(filterx_func_parse_csv, test_values_without_columns)
{
  const gchar *with_empty_values[] = { "", "x", "", "y" };
  _assert_parse_csv_list(",x,,y,", with_empty_values, G_N_ELEMENTS(with_empty_values));

  const gchar *with_a_quoted_value[] = { "x", "y,z", "", "w" };
  _assert_parse_csv_list("x,\"y,z\",,w", with_a_quoted_value, G_N_ELEMENTS(with_a_quoted_value));

  _assert_parse_csv_list("", NULL, 0);
}

Test(filterx_func_parse_csv, test_nul_byte_ends_the_input)
{
  GList *args = g_list_append(NULL, filterx_function_arg_new(NULL,
                                                             filterx_literal_new(filterx_string_new("a\0b,c", 5))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_parse_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);

  FilterXObject *obj = init_and_eval_expr(func);
  cr_assert_not_null(obj);

  GString *repr = scratch_buffers_alloc();
  cr_assert(filterx_object_repr(obj, repr));
  cr_assert_str_eq(repr->str, "[\"a\"]");

  filterx_object_unref(obj);
  filterx_expr_unref(func);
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

TestSuite(filterx_func_parse_csv, .init = setup, .fini = teardown);
