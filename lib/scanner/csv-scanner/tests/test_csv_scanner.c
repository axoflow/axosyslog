/*
 * Copyright (c) 2015-2017 Balabit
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
#include <stdio.h>

#include "scratch-buffers.h"
#include "apphook.h"
#include "csv-scanner.h"
#include "string-list.h"

CSVScannerOptions options;
CSVScanner scanner;

CSVScannerOptions *
_default_options(void)
{
  csv_scanner_options_clean(&options);
  csv_scanner_options_set_delimiters(&options, ",");
  csv_scanner_options_set_quote_pairs(&options, "\"\"''");
  csv_scanner_options_set_flags(&options, CSV_SCANNER_STRIP_WHITESPACE);
  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_DOUBLE_CHAR);

  return &options;
}

CSVScannerOptions *
_default_options_with_flags(gint flags)
{
  CSVScannerOptions *o;
  o = _default_options();
  csv_scanner_options_set_flags(&options, flags);
  return o;
}

static gboolean
_column_index_equals(gint column)
{
  return csv_scanner_get_current_column(&scanner) == column;
}

static gboolean
_column_equals(gint column, const gchar *value)
{
  if (!_column_index_equals(column))
    return FALSE;

  if (strcmp(csv_scanner_get_current_value(&scanner), value) != 0)
    return FALSE;

  gsize start, end;
  if (csv_scanner_get_value_slice(&scanner, &start, &end))
    {
      if (end - start != strlen(value))
        return FALSE;

      if (memcmp(&scanner.input[start], value, end-start) != 0)
        return FALSE;
    }
  return TRUE;
}

static gboolean
_scan_complete(void)
{
  return csv_scanner_is_scan_complete(&scanner);
}

static gboolean
_scan_next(void)
{
  return csv_scanner_scan_next(&scanner);
}

static gboolean
_append_rest(void)
{
  return csv_scanner_append_rest(&scanner);
}

Test(csv_scanner, simple_comma_separate_values)
{
  csv_scanner_init(&scanner, _default_options(), "val1,val2,val3", -1);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "val1"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "val2"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "val3"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, null_value)
{
  _default_options();
  csv_scanner_options_set_null_value(&options, "null");
  csv_scanner_init(&scanner, &options, "val1,null,val3", -1);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "val1"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, ""));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "val3"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, empty_input_with_some_expected_columns)
{
  csv_scanner_init(&scanner, _default_options(), "", -1);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));
  cr_expect(not(_scan_next()));
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, empty_input_with_no_columns)
{
  csv_scanner_init(&scanner, _default_options(), "", -1);
  csv_scanner_set_expected_columns(&scanner, 0);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));
  cr_expect(not(_scan_next()));
  cr_expect(_column_index_equals(0));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, partial_input)
{
  csv_scanner_init(&scanner, _default_options(), "val1,val2", -1);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "val1"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "val2"));
  cr_expect(not(_scan_complete()));

  cr_expect(not(_scan_next()));
  cr_expect(_column_index_equals(2));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(not(_scan_complete()));
  cr_expect(_column_index_equals(2));
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, strip_whitespace_will_not_strip_delimiter_characters)
{
  csv_scanner_init(&scanner, _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE), "foo\t\tbaz", -1);
  csv_scanner_set_expected_columns(&scanner, 3);
  csv_scanner_options_set_delimiters(&options, "\t");

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, ""));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "baz"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, strip_whitespace_will_strips_spaces_while_not_stripping_delimiter_characters)
{
  csv_scanner_init(&scanner, _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE),
                   "'\t\t  foo  \t\t'\t  \t  baz  ", -1);
  csv_scanner_set_expected_columns(&scanner, 3);
  csv_scanner_options_set_delimiters(&options, "\t");

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, ""));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "baz"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, strip_whitespace_and_quoted_values_will_strip_embedded_whitespace)
{
  csv_scanner_init(&scanner, _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE), "  foo  \t  \t  baz  ", -1);
  csv_scanner_set_expected_columns(&scanner, 3);
  csv_scanner_options_set_delimiters(&options, "\t");

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, ""));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "baz"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, greedy_column)
{
  csv_scanner_init(&scanner, _default_options_with_flags(CSV_SCANNER_GREEDY), "foo,bar,baz", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, "bar,baz"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, append_rest)
{
  csv_scanner_init(&scanner, _default_options(), "foo,bar,baz", -1);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(_column_equals(0, "foo"));
  cr_expect(not(_scan_complete()));

  cr_expect(_append_rest());
  cr_expect(_column_index_equals(0));
  cr_expect(_column_equals(0, "foo,bar,baz"));
  cr_expect(not(_scan_complete()));

  cr_expect(_append_rest());
  cr_expect(_column_index_equals(0));
  cr_expect(_column_equals(0, "foo,bar,baz"));
  cr_expect(not(_scan_complete()));

  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());

  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, greedy_column_strip_whitespace)
{
  csv_scanner_init(&scanner, _default_options_with_flags(CSV_SCANNER_GREEDY|CSV_SCANNER_STRIP_WHITESPACE),
                   "foo,  bar,baz  ", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, "bar,baz"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, greedy_column_null_value)
{
  _default_options_with_flags(CSV_SCANNER_GREEDY|CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_null_value(&options, "bar,baz");
  csv_scanner_init(&scanner, &options, "foo,  bar,baz  ", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, ""));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escape_double_char)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_DOUBLE_CHAR);
  csv_scanner_init(&scanner, &options, "foo,\"this is a single quote \"\" character\"", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, "this is a single quote \" character"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escape_backslash)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_BACKSLASH);
  csv_scanner_init(&scanner, &options, "foo,\"this is a single quote \\\" character\\n\"", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, "this is a single quote \" charactern"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escape_backslash_sequences)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES);
  csv_scanner_init(&scanner, &options, "foo,\"\\\"\\a\\b\\f\\t\\v\\r\\n\\\"\"", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, "\"\a\b\f\t\v\r\n\""));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escape_backslash_x_sequences)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES);
  csv_scanner_init(&scanner, &options, "foo,\"\\x41\\x00\\x40\"", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, "A\x00@"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}


Test(csv_scanner, escape_backslash_invalid_x_sequence)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES);
  csv_scanner_init(&scanner, &options, "foo,\"\\x4Q\"", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_index_equals(1));
  cr_expect(_column_equals(1, "x4Q"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, columnless_no_flags)
{
  csv_scanner_init(&scanner, _default_options(), "val1,val2,val3", -1);
  csv_scanner_set_expected_columns(&scanner, 0);

  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(eq(str, csv_scanner_get_current_value(&scanner), "val1"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(eq(str, csv_scanner_get_current_value(&scanner), "val2"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(eq(str, csv_scanner_get_current_value(&scanner), "val3"));
  cr_expect(not(_scan_complete()));

  /* go past the last column */
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escaped_unquoted_delimiter)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER);
  csv_scanner_options_set_delimiters(&options, "|");
  csv_scanner_init(&scanner, &options, "first|foo\\|bar\\|ba\\z|last", -1);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "first"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "foo|bar|ba\\z"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "last"));
  cr_expect(not(_scan_complete()));

  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escaped_unquoted_default_comma_delimiter)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER);
  csv_scanner_init(&scanner, &options, "foo\\,bar,last", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo,bar"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "last"));
  cr_expect(not(_scan_complete()));

  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escaped_unquoted_default_comma_multiple_quoted_delimiters)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER);
  csv_scanner_init(&scanner, &options, "foo\\,bar\\,baz,last", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo,bar,baz"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "last"));
  cr_expect(not(_scan_complete()));

  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escaped_unquoted_default_comma_backslash_in_value)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER);
  csv_scanner_init(&scanner, &options, "foo\\',bar,last", -1);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo'"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "bar"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "last"));
  cr_expect(not(_scan_complete()));

  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escaped_unquoted_default_comma_backslash_outside_of_the_value)
{
  _default_options_with_flags(CSV_SCANNER_STRIP_WHITESPACE);

  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER);
  csv_scanner_init(&scanner, &options, "foo,bar\\,last", -1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_column_index_equals(0));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo"));
  cr_expect(not(_scan_complete()));

  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "bar,last"));
  cr_expect(not(_scan_complete()));

  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

static gchar *unterminated_input;

/* scans a copy of the first input_len bytes of input, without a NUL after them */
static void
_init_unterminated(CSVScannerOptions *o, const gchar *input, gsize input_len)
{
  g_free(unterminated_input);
  unterminated_input = g_malloc(input_len);
  memcpy(unterminated_input, input, input_len);
  csv_scanner_init(&scanner, o, unterminated_input, input_len);
}

Test(csv_scanner, input_length_ends_the_last_value)
{
  _init_unterminated(_default_options(), "a,b,cd", 5);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "a"));
  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "b"));
  cr_expect(_scan_next());
  cr_expect(_column_equals(2, "c"));
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, input_length_ends_the_greedy_column)
{
  _init_unterminated(_default_options_with_flags(CSV_SCANNER_GREEDY), "a,bcd", 4);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "a"));
  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "bc"));
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, input_length_ends_a_quoted_value)
{
  _init_unterminated(_default_options(), "\"abc\",x", 3);
  csv_scanner_set_expected_columns(&scanner, 1);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "ab"));
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, closing_quote_at_the_end_of_the_input)
{
  _init_unterminated(_default_options(), "\"ab\"", 4);
  csv_scanner_set_expected_columns(&scanner, 1);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "ab"));
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, input_length_ends_an_x_sequence)
{
  _default_options();
  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES);
  _init_unterminated(&options, "\"\\x41\"", 4);
  csv_scanner_set_expected_columns(&scanner, 1);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "x4"));
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, string_delimiter_past_the_input_length_does_not_match)
{
  _default_options();
  csv_scanner_options_set_string_delimiters(&options, g_list_append(NULL, g_strdup("::")));
  _init_unterminated(&options, "a::b", 2);
  csv_scanner_set_expected_columns(&scanner, 1);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "a:"));
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, escaped_unquoted_backslash_at_the_end_of_the_input)
{
  _default_options_with_flags(0);
  csv_scanner_options_set_dialect(&options, CSV_SCANNER_ESCAPE_UNQUOTED_DELIMITER);
  _init_unterminated(&options, "foo,bar\\", 8);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "foo"));
  cr_expect(_scan_next());
  cr_expect(_column_equals(1, "bar\\"));
  csv_scanner_deinit(&scanner);
}

/* compares the value by its length, so that it may contain a NUL */
static gboolean
_column_equals_len(gint column, const gchar *value, gsize value_len)
{
  return _column_index_equals(column) &&
         csv_scanner_get_current_value_len(&scanner) == value_len &&
         memcmp(csv_scanner_get_current_value(&scanner), value, value_len) == 0;
}

Test(csv_scanner, embedded_nul_is_part_of_the_value)
{
  /* a NUL inside a value and at its start */
  const gchar input[] = "a,b\0c,\0d";

  csv_scanner_init(&scanner, _default_options(), input, sizeof(input) - 1);
  csv_scanner_set_expected_columns(&scanner, 3);

  cr_expect(_scan_next());
  cr_expect(_column_equals(0, "a"));
  cr_expect(_scan_next());
  cr_expect(_column_equals_len(1, "b\0c", 3));
  cr_expect(_scan_next());
  cr_expect(_column_equals_len(2, "\0d", 2));
  cr_expect(not(_scan_next()));
  cr_expect(_scan_complete());
  csv_scanner_deinit(&scanner);
}

Test(csv_scanner, null_value_does_not_match_a_value_with_a_nul_after_it)
{
  const gchar input[] = "null\0x,null";

  _default_options();
  csv_scanner_options_set_null_value(&options, "null");
  csv_scanner_init(&scanner, &options, input, sizeof(input) - 1);
  csv_scanner_set_expected_columns(&scanner, 2);

  cr_expect(_scan_next());
  cr_expect(_column_equals_len(0, "null\0x", 6));
  cr_expect(_scan_next());
  cr_expect(_column_equals(1, ""));
  csv_scanner_deinit(&scanner);
}

typedef struct _QuotedEscape
{
  CSVScannerDialect dialect;
  gchar quote;
  const gchar *escaped;
  const gchar *unescaped;
} QuotedEscape;

/* the scan of quoted values looks at 8 bytes at a time: an escape must be found at any offset */
Test(csv_scanner, quoted_escape_at_every_position)
{
  const QuotedEscape cases[] =
  {
    { CSV_SCANNER_ESCAPE_BACKSLASH, '"', "\\\"", "\"" },
    { CSV_SCANNER_ESCAPE_BACKSLASH, '\'', "\\'", "'" },
    { CSV_SCANNER_ESCAPE_BACKSLASH, '\'', "\"", "\"" },
    { CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES, '"', "\\n", "\n" },
    { CSV_SCANNER_ESCAPE_DOUBLE_CHAR, '"', "\"\"", "\"" },
    { CSV_SCANNER_ESCAPE_DOUBLE_CHAR, '\'', "''", "'" },
    { CSV_SCANNER_ESCAPE_DOUBLE_CHAR, '"', "\\", "\\" },
    { CSV_SCANNER_ESCAPE_NONE, '"', "\\", "\\" },
  };
  const gchar filler[] = "abcdefghijklmnopqrstuvwx";

  for (gsize i = 0; i < G_N_ELEMENTS(cases); i++)
    {
      const QuotedEscape *c = &cases[i];

      for (gsize pos = 0; pos <= sizeof(filler) - 1; pos++)
        {
          gchar *input = g_strdup_printf("%c%.*s%s%s%c,tail", c->quote, (gint) pos, filler, c->escaped, filler + pos,
                                         c->quote);
          gchar *expected = g_strdup_printf("%.*s%s%s", (gint) pos, filler, c->unescaped, filler + pos);

          _default_options();
          csv_scanner_options_set_dialect(&options, c->dialect);
          csv_scanner_init(&scanner, &options, input, -1);
          csv_scanner_set_expected_columns(&scanner, 2);

          cr_assert(_scan_next(), "case #%" G_GSIZE_FORMAT " at position %" G_GSIZE_FORMAT, i, pos);
          cr_assert(_column_equals(0, expected), "case #%" G_GSIZE_FORMAT " at position %" G_GSIZE_FORMAT
                    ", got %s", i, pos, csv_scanner_get_current_value(&scanner));
          cr_assert(_scan_next());
          cr_assert(_column_equals(1, "tail"));

          csv_scanner_deinit(&scanner);
          g_free(expected);
          g_free(input);
        }
    }
}

Test(csv_scanner, many_quoted_values)
{
  GString *input = g_string_new(NULL);
  const gint columns = 100;

  for (gint i = 0; i < columns; i++)
    g_string_append_printf(input, "%s\"value with \"\"quotes\"\" number %d\"", i ? "," : "", i);

  csv_scanner_init(&scanner, _default_options(), input->str, input->len);
  csv_scanner_set_expected_columns(&scanner, columns);

  for (gint i = 0; i < columns; i++)
    {
      gchar *expected = g_strdup_printf("value with \"quotes\" number %d", i);

      cr_assert(_scan_next());
      cr_assert(_column_equals(i, expected), "column %d: %s", i, csv_scanner_get_current_value(&scanner));
      g_free(expected);
    }
  cr_assert(not(_scan_next()));
  cr_assert(_scan_complete());

  csv_scanner_deinit(&scanner);
  g_string_free(input, TRUE);
}

static void
setup(void)
{
  app_startup();
}

static void
teardown(void)
{
  g_clear_pointer(&unterminated_input, g_free);
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(csv_scanner, .init = setup, .fini = teardown);
