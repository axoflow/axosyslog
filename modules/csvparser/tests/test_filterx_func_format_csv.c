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

#include "filterx-func-format-csv.h"
#include "filterx-func-parse-csv.h"
#include "filterx/expr-literal.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/object-null.h"
#include "filterx/json-repr.h"

#include "apphook.h"
#include "scratch-buffers.h"

static void
_assert_format_csv_init_fail(GList *args)
{
  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_format_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, func));
  cr_assert(not(zero(ptr, err)));
  g_error_free(err);
}

static void
_assert_format_csv(GList *args, const gchar *expected_output)
{
  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_format_csv_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);
  cr_assert(not(zero(ptr, obj)));

  const gchar *output = filterx_string_get_value_as_cstr(obj);
  cr_assert(not(zero(ptr, output)));

  cr_assert(eq(str, output, expected_output));

  filterx_object_unref(obj);
  filterx_expr_unref(func);
}

Test(filterx_func_format_csv, test_invalid_args)
{
  GList *args = NULL;

  /* no args */
  _assert_format_csv_init_fail(NULL);

  /* empty args */
  args = g_list_append(args, filterx_function_arg_new(NULL, NULL));
  _assert_format_csv_init_fail(args);
  args = NULL;

  /* non literal delimiter */
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new("delimiter", filterx_object_expr_new(filterx_string_new(",",
                                                      -1))));
  _assert_format_csv_init_fail(args);
  args = NULL;

  /* too long delimiter */
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new("delimiter", filterx_literal_new(filterx_string_new(",!@#$",
                                                      -1))));
  _assert_format_csv_init_fail(args);
  args = NULL;

  /* too_many_args */
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new("=", -1))));
  _assert_format_csv_init_fail(args);
  args = NULL;
}

Test(filterx_func_format_csv, test_array_mode_with_default_delimiter)
{
  FilterXExpr *csv_data = filterx_literal_new(filterx_object_from_json("[\"foo\", \"bar\", \"baz\"]", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));

  _assert_format_csv(args, "foo,bar,baz");
}

Test(filterx_func_format_csv, test_array_mode_with_custom_delimiter)
{
  FilterXExpr *csv_data = filterx_literal_new(filterx_object_from_json("[\"foo\", \"bar\", \"baz\"]", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(";", -1))));

  _assert_format_csv(args, "foo;bar;baz");
}

Test(filterx_func_format_csv, test_array_mode_skip_column_names)
{
  FilterXExpr *csv_data = filterx_literal_new(filterx_object_from_json("[\"foo\", \"bar\", \"baz\"]", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS,
                                                      filterx_object_expr_new(filterx_object_from_json("[\"col1\",\"col2\"]", -1, NULL))));

  _assert_format_csv(args, "foo,bar,baz");
}

Test(filterx_func_format_csv, test_dict_mode_without_column_names_with_default_delimiter)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));

  _assert_format_csv(args, "foo,bar,baz");
}

Test(filterx_func_format_csv, test_dict_mode_without_column_names_with_custom_delimiter)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(";", -1))));

  _assert_format_csv(args, "foo;bar;baz");
}

Test(filterx_func_format_csv, test_dict_mode_with_column_names_with_default_delimiter)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS,
                                                      filterx_object_expr_new(filterx_object_from_json("[\"col2\",\"col1\"]", -1, NULL))));

  _assert_format_csv(args, "bar,foo");
}

Test(filterx_func_format_csv, test_dict_mode_with_column_names_with_custom_delimiter)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(";", -1))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS,
                                                      filterx_object_expr_new(filterx_object_from_json("[\"col3\",\"col1\"]", -1, NULL))));

  _assert_format_csv(args, "baz;foo");
}

Test(filterx_func_format_csv, test_add_double_quotes_when_delimiter_character_occours_in_data)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"fo;o\",\"col2\":\"b;ar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(";", -1))));

  // foo and bar gets double qouted since they contain delimiter character
  _assert_format_csv(args, "\"fo;o\";\"b;ar\";baz");
}

Test(filterx_func_format_csv, test_escape_existing_double_quotes_in_case_of_adding_double_quotes)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"\\\"fo;o\\\"\",\"col2\":\"b;ar\",\"col3\":\"\\\"baz\\\"\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DELIMITER,
                                                      filterx_literal_new(filterx_string_new(";", -1))));

  // foo's ("fo;o") double quotes need to be escaped, since it contains delimiter character and gets double quoted
  // baz's ("baz") dobule quotes remain intact since won't be double quoted by the formatter
  _assert_format_csv(args, "\"\\\"fo;o\\\"\";\"b;ar\";\"baz\"");
}

Test(filterx_func_format_csv, test_dict_mode_fills_remaining_cols_with_default_default_value)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS,
                                                      filterx_object_expr_new(filterx_object_from_json("[\"col1\",\"col2\",\"col3\",\"more\",\"cols\"]", -1, NULL))));

  _assert_format_csv(args, "foo,bar,baz,,");
}

Test(filterx_func_format_csv, test_dict_mode_fills_remaining_cols_with_non_default_default_value)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS,
                                                      filterx_object_expr_new(filterx_object_from_json("[\"col1\",\"col2\",\"col3\",\"more\",\"cols\"]", -1, NULL))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DEFAULT_VALUE,
                                                      filterx_literal_new(filterx_string_new("null", -1))));

  _assert_format_csv(args, "foo,bar,baz,null,null");
}

Test(filterx_func_format_csv, test_dict_mode_default_value_repr_must_be_literal)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS,
                                                      filterx_object_expr_new(filterx_object_from_json("[\"col1\",\"col2\",\"col3\",\"more\",\"cols\"]", -1, NULL))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DEFAULT_VALUE,
                                                      filterx_object_expr_new(filterx_string_new("null", -1))));

  _assert_format_csv_init_fail(args);
}

Test(filterx_func_format_csv, test_dict_mode_default_value_repr_must_be_string)
{
  FilterXExpr *csv_data = filterx_literal_new(
                            filterx_object_from_json("{\"col1\":\"foo\",\"col2\":\"bar\",\"col3\":\"baz\"}", -1, NULL));
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, csv_data));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS,
                                                      filterx_object_expr_new(filterx_object_from_json("[\"col1\",\"col2\",\"col3\",\"more\",\"cols\"]", -1, NULL))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DEFAULT_VALUE,
                                                      filterx_literal_new(filterx_null_new())));

  _assert_format_csv_init_fail(args);
}
static void
_assert_format_csv_list_with_dialect(const gchar *list_json, const gchar *dialect, const gchar *expected_output)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL,
                                                      filterx_literal_new(filterx_object_from_json(list_json, -1, NULL))));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DIALECT,
                                                      filterx_literal_new(filterx_string_new(dialect, -1))));
  _assert_format_csv(args, expected_output);
}

Test(filterx_func_format_csv, test_dialect_escape_double_char)
{
  _assert_format_csv_list_with_dialect("[\"plain\", \"a,b\", \"say \\\"hi\\\"\", \"back\\\\slash\", \"new\\nline\"]",
                                       "escape-double-char",
                                       "plain,\"a,b\",\"say \"\"hi\"\"\",back\\slash,\"new\nline\"");
}

Test(filterx_func_format_csv, test_dialect_escape_backslash)
{
  _assert_format_csv_list_with_dialect("[\"plain\", \"a,b\", \"say \\\"hi\\\"\", \"back\\\\slash\", \"new\\nline\"]",
                                       "escape-backslash",
                                       "plain,\"a,b\",\"say \\\"hi\\\"\",\"back\\\\slash\",new\nline");
}

Test(filterx_func_format_csv, test_dialect_escape_backslash_with_sequences)
{
  _assert_format_csv_list_with_dialect("[\"plain\", \"a,b\", \"say \\\"hi\\\"\", \"back\\\\slash\", \"new\\nline\"]",
                                       "escape-backslash-with-sequences",
                                       "plain,\"a,b\",\"say \\\"hi\\\"\",\"back\\\\slash\",\"new\\nline\"");
}

Test(filterx_func_format_csv, test_dialect_escape_none)
{
  _assert_format_csv_list_with_dialect("[\"plain\", \"a,b\", \"say \\\"hi\\\"\", \"back\\\\slash\", \"'tis\"]",
                                       "escape-none",
                                       "plain,\"a,b\",say \"hi\",back\\slash,\"'tis\"");
}

/* the special bytes of values longer than a word are found 8 bytes at a time, and in the tail after the last word */
Test(filterx_func_format_csv, test_dialect_long_values)
{
  _assert_format_csv_list_with_dialect("[\"01234567\\\"9\", \"0123456789abcdef\\r\", \"nothing to quote here\"]",
                                       "escape-double-char",
                                       "\"01234567\"\"9\",\"0123456789abcdef\r\",nothing to quote here");
  _assert_format_csv_list_with_dialect("[\"01234567\\u00019\", \"0123456789abcdef\\\\\", \"nothing to quote here\"]",
                                       "escape-backslash-with-sequences",
                                       "\"01234567\\x019\",\"0123456789abcdef\\\\\",nothing to quote here");
}

Test(filterx_func_format_csv, test_dialect_invalid)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DIALECT,
                                                      filterx_literal_new(filterx_string_new("escape-everything", -1))));
  _assert_format_csv_init_fail(args);

  args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new(FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DIALECT,
                                                      filterx_object_expr_new(filterx_string_new("escape-none", -1))));
  _assert_format_csv_init_fail(args);
}

static FilterXObject *
_eval_function(FilterXExpr *(*ctor)(FilterXFunctionArgs *, GError **), GList *args)
{
  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = ctor(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, err));

  FilterXObject *result = init_and_eval_expr(func);
  cr_assert(not(zero(ptr, result)));
  filterx_expr_unref(func);
  return result;
}

static FilterXObject *
_call_with_dialect(FilterXExpr *(*ctor)(FilterXFunctionArgs *, GError **), FilterXObject *input,
                   const gchar *dialect_arg_name, const gchar *dialect)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(input)));
  args = g_list_append(args, filterx_function_arg_new(dialect_arg_name,
                                                      filterx_literal_new(filterx_string_new(dialect, -1))));
  return _eval_function(ctor, args);
}

/* parse_csv() with the same dialect reads back what format_csv() wrote */
Test(filterx_func_format_csv, test_dialect_round_trips_through_parse_csv)
{
  const gchar *values_json = "[\"plain\",\"a,b\",\"say \\\"hi\\\"\",\"back\\\\slash\","
                             "\"new\\nline\",\"tab\\there\",\"back\\bspace\",\"form\\ffeed\","
                             "\"'tis\",\"'a'b\",\"it's\","
                             /* longer than a word: in the second word, in the tail after two words, nowhere */
                             "\"01234567,9\",\"0123456789abcdef\\\"\",\"0123456789abcdef\\tx\","
                             "\"a longer value without anything to quote\"]";
  const gchar *dialects[] = { "escape-double-char", "escape-backslash", "escape-backslash-with-sequences" };

  for (gsize i = 0; i < G_N_ELEMENTS(dialects); i++)
    {
      FilterXObject *csv = _call_with_dialect(filterx_function_format_csv_new,
                                              filterx_object_from_json(values_json, -1, NULL),
                                              FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DIALECT, dialects[i]);
      FilterXObject *parsed = _call_with_dialect(filterx_function_parse_csv_new, csv,
                                                 FILTERX_FUNC_PARSE_CSV_ARG_NAME_DIALECT, dialects[i]);

      GString *parsed_json = g_string_new(NULL);
      cr_assert(filterx_object_format_json(parsed, parsed_json));
      cr_assert(eq(str, parsed_json->str, values_json), "dialect %s", dialects[i]);

      g_string_free(parsed_json, TRUE);
      filterx_object_unref(parsed);
    }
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

TestSuite(filterx_func_format_csv, .init = setup, .fini = teardown);
