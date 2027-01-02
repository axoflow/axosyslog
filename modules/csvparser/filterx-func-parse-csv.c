/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2024 shifter
 *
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

#include "filterx-func-parse-csv.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-literal-container.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-globals.h"
#include "filterx/object-extractor.h"
#include "filterx/object-message-value.h"
#include "filterx/object-null.h"
#include "filterx/filterx-object.h"
#include "filterx/object-dict.h"
#include "filterx/filterx-mapping.h"
#include "filterx/object-list.h"
#include "filterx/filterx-sequence.h"

#include "scanner/csv-scanner/csv-scanner.h"
#include "parser/parser-expr.h"
#include "scratch-buffers.h"
#include "str-utils.h"
#include "csvparser.h"

typedef struct FilterXFunctionParseCSV_
{
  FilterXFunction super;
  FilterXExpr *msg;
  CSVScannerOptions options;
  FilterXExpr *string_delimiters;
  FilterXExpr *columns;
} FilterXFunctionParseCSV;

static gboolean
_parse_list_argument(FilterXFunctionParseCSV *self, FilterXExpr *list_expr, GList **list, const gchar *arg_name)
{
  gboolean result = FALSE;
  if (!list_expr)
    return TRUE;
  FilterXObject *obj = filterx_expr_eval(list_expr);
  if (!obj)
    return FALSE;

  FilterXObject *list_obj = filterx_ref_unwrap_ro(obj);
  if (!filterx_object_is_type(list_obj, &FILTERX_TYPE_NAME(sequence)))
    {
      filterx_eval_push_error_info_printf("Failed to initialize parse_csv()",
                                          "Argument %s must be a list, got: %s",
                                          arg_name, filterx_object_get_type_name(obj));
      goto exit;
    }

  guint64 size;
  if (!filterx_object_len(list_obj, &size))
    {
      filterx_eval_push_error_static_info("Failed to initialize parse_csv()", "len() method failed");
      return FALSE;
    }

  for (guint64 i = 0; i < size; i++)
    {
      FilterXObject *elt = filterx_sequence_get_subscript(list_obj, i);

      gchar *val;
      if (filterx_object_extract_string_dup(elt, &val))
        *list = g_list_append(*list, val);
      filterx_object_unref(elt);
    }

  result = TRUE;
exit:
  filterx_object_unref(obj);
  return result;
}

static inline gboolean
_parse_columns_argument(FilterXFunctionParseCSV *self, FilterXObject **columns)
{
  if (!self->columns)
    {
      *columns = NULL;
      return TRUE;
    }

  *columns = filterx_expr_eval(self->columns);
  if (!(*columns))
    {
      return FALSE;
    }

  return TRUE;
}

static inline gboolean
_parse_msg_argument(FilterXFunctionParseCSV *self, FilterXObject **input_obj, const gchar **input, gsize *input_len)
{
  FilterXObject *result = filterx_expr_eval(self->msg);
  if (!result)
    {
      return FALSE;
    }

  if (!filterx_object_extract_string_ref(result, input, input_len))
    {
      filterx_eval_push_error_info_printf("Failed to evaluate parse_csv()",
                                          "Input must be a string, got: %s. " FILTERX_FUNC_PARSE_CSV_USAGE,
                                          filterx_object_get_type_name(result));
      filterx_object_unref(result);
      return FALSE;
    }
  *input_obj = result;
  return TRUE;
}

static inline void
_init_scanner(FilterXFunctionParseCSV *self, GList *string_delimiters, gint num_of_cols, const gchar *input,
              CSVScanner *scanner, CSVScannerOptions *local_opts)
{
  CSVScannerOptions *opts = &self->options;

  if (string_delimiters)
    {
      csv_scanner_options_copy(local_opts, &self->options);
      opts = local_opts;
      csv_scanner_options_set_string_delimiters(local_opts, string_delimiters);
    }

  csv_scanner_init(scanner, opts, input);
  csv_scanner_set_expected_columns(scanner, num_of_cols);
}

static gboolean
_store_value(FilterXObject *result, FilterXObject *columns, gboolean is_list_object, guint64 index,
             FilterXObject **val)
{
  if (!columns)
    return filterx_sequence_append(result, val);

  /* if it is a list we can avoid ref/unref here */
  if (is_list_object)
    return filterx_object_set_subscript(result, filterx_list_peek_subscript(columns, index), val);

  FilterXObject *column = filterx_sequence_get_subscript(columns, index);
  gboolean ok = filterx_object_set_subscript(result, column, val);
  filterx_object_unref(column);
  return ok;
}

static gboolean
_scan_values(FilterXFunctionParseCSV *self, FilterXObject *result, FilterXObject *input_obj, const gchar *input,
             gsize start_offset, FilterXObject *columns, gboolean is_list_object, guint64 start_index,
             guint64 num_of_columns, GList *string_delimiters)
{
  CSVScannerOptions local_opts = {0};
  CSVScanner scanner;
  _init_scanner(self, string_delimiters, columns ? num_of_columns - start_index : 0, input, &scanner, &local_opts);
  csv_scanner_skip_to(&scanner, start_offset);

  guint64 index = start_index;
  gboolean ok = TRUE;
  /* the scanner takes 0 expected columns as unlimited */
  gboolean finished = columns && index >= num_of_columns;
  while (!finished && csv_scanner_scan_next(&scanner) && ok)
    {
      const gchar *value = csv_scanner_get_current_value(&scanner);
      gsize value_len = csv_scanner_get_current_value_len(&scanner);
      FilterXObject *val;
      gsize start, end;

      if (csv_scanner_get_value_slice(&scanner, &start, &end))
        val = filterx_string_new_slice(input_obj, start, end);
      else
        val = filterx_string_new(value, value_len);
      ok = _store_value(result, columns, is_list_object, index, &val);
      filterx_object_unref(val);

      index++;
      if (columns)
        finished = (index >= num_of_columns);
    }
  csv_scanner_options_clean(&local_opts);
  csv_scanner_deinit(&scanner);
  return ok;
}

/*
 * With options that leave unquoted values alone (see
 * csv_scanner_options_allow_plain_unquoted_values()), a value that does not
 * start with a quote character is everything up to the next ',', and the
 * scanner is not needed for it.  A NUL byte ends the input for the scanner,
 * so such an input is left to it.
 */
static gboolean
_can_split_plain_values(FilterXFunctionParseCSV *self, const gchar *input, gsize input_len, GList *string_delimiters)
{
  return !string_delimiters &&
         (self->options.flags & CSV_SCANNER_GREEDY) == 0 &&
         csv_scanner_options_allow_plain_unquoted_values(&self->options) &&
         !memchr(input, '\0', input_len);
}

/*
 * Split the values up to the first one that starts with a quote character.
 * Returns the offset of that value, or @input_len if there was none, in
 * which case no values are left: like with the scanner, a delimiter at the
 * very end does not start another value.
 */
static gboolean
_split_plain_values(FilterXObject *result, FilterXObject *input_obj, const gchar *input, gsize input_len,
                    FilterXObject *columns, gboolean is_list_object, guint64 num_of_columns,
                    guint64 *index, gsize *offset)
{
  const gchar *input_end = input + input_len;
  const gchar *value = input;

  while (value < input_end && (!columns || *index < num_of_columns))
    {
      if (*value == '"' || *value == '\'')
        break;

      const gchar *delim = memchr(value, ',', input_end - value);
      if (!delim)
        delim = input_end;

      FilterXObject *val = filterx_string_new_slice(input_obj, value - input, delim - input);
      gboolean ok = _store_value(result, columns, is_list_object, *index, &val);
      filterx_object_unref(val);
      if (!ok)
        return FALSE;

      (*index)++;
      value = delim < input_end ? delim + 1 : input_end;
    }

  *offset = (value < input_end && (!columns || *index < num_of_columns)) ? value - input : input_len;
  return TRUE;
}

static FilterXObject *
_run_parsing(FilterXFunctionParseCSV *self,
             FilterXObject *input_obj,
             const gchar *input, gsize input_len,
             FilterXObject *columns, GList *string_delimiters)
{
  guint64 num_of_columns = 0;
  FilterXObject *result = NULL;

  if (columns)
    {
      columns = filterx_ref_unwrap_ro(columns);
      if (!filterx_object_len(columns, &num_of_columns))
        {
          filterx_eval_push_error_static_info("Failed to initialize parse_csv()",
                                              "len() method failed on " FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS " argument");
          return NULL;
        }
      result = filterx_dict_sized_new_bare(num_of_columns);
    }
  else
    result = filterx_list_new_bare();

  gboolean is_list_object = columns && filterx_object_is_type(columns, &FILTERX_TYPE_NAME(list));
  gboolean ok = TRUE;
  gboolean scan = TRUE;
  guint64 index = 0;
  gsize offset = 0;

  if (_can_split_plain_values(self, input, input_len, string_delimiters))
    {
      ok = _split_plain_values(result, input_obj, input, input_len, columns, is_list_object, num_of_columns,
                               &index, &offset);
      scan = offset < input_len;
    }

  /* the rest, from the first quoted value, or all of it if it could not be split */
  if (ok && scan)
    ok = _scan_values(self, result, input_obj, input, offset, columns, is_list_object, index, num_of_columns,
                      string_delimiters);

  if (!ok)
    {
      filterx_object_unref(result);
      filterx_eval_push_error("Failed to store value in parse_csv()", NULL);
      return NULL;
    }
  /* nobody else sees the result while it is being filled, so it is only
   * wrapped for copy-on-write at the end */
  filterx_object_cow_prepare(&result);
  return result;
}

static FilterXObject *
_eval_parse_csv(FilterXExpr *s)
{
  FilterXFunctionParseCSV *self = (FilterXFunctionParseCSV *) s;
  FilterXObject *result = NULL;

  GList *string_delimiters = NULL;
  FilterXObject *input_obj = NULL;
  const gchar *input;
  gsize input_len;
  FilterXObject *columns = NULL;

  if (!_parse_msg_argument(self, &input_obj, &input, &input_len))
    goto exit;

  if (!_parse_columns_argument(self, &columns))
    goto exit;

  if (!_parse_list_argument(self, self->string_delimiters, &string_delimiters,
                            FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRING_DELIMITERS))
    goto exit;

  /* NOTE: string_delimiters is not freed unless we do run_parsing(), which
   * we do unconditionally, just below.  This is not a great solution, but I
   * am fixing that another time.  */

  /* make sure input is zero terminated */
  APPEND_ZERO(input, input, input_len);
  result = _run_parsing(self, input_obj, input, input_len, columns, string_delimiters);

exit:
  filterx_object_unref(columns);
  filterx_object_unref(input_obj);
  return result;
}

static void
_free(FilterXExpr *s)
{
  FilterXFunctionParseCSV *self = (FilterXFunctionParseCSV *) s;
  filterx_expr_unref(self->msg);
  filterx_expr_unref(self->columns);
  filterx_expr_unref(self->string_delimiters);
  csv_scanner_options_clean(&self->options);
  filterx_function_free_method(&self->super);
}

static FilterXExpr *
_extract_msg_expr(FilterXFunctionArgs *args, GError **error)
{
  FilterXExpr *msg_expr = filterx_function_args_get_expr(args, 0);
  if (!msg_expr)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "argument must be set: msg_str. " FILTERX_FUNC_PARSE_CSV_USAGE);
      return NULL;
    }

  return msg_expr;
}

static FilterXExpr *
_extract_columns_expr(FilterXFunctionArgs *args, GError **error)
{
  return filterx_function_args_get_named_expr(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_COLUMNS);
}

static FilterXExpr *
_extract_stringdelimiters_expr(FilterXFunctionArgs *args, GError **error)
{
  return filterx_function_args_get_named_expr(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRING_DELIMITERS);
}

static gboolean
_set_quote_pair(gsize i, FilterXExpr *qpair, gpointer user_data)
{
  GString *quotes = ((gpointer *) user_data)[0];
  const gchar **error_str = ((gpointer *) user_data)[1];

  if (!filterx_expr_is_literal(qpair))
    goto error;

  FilterXObject *quote_pair = filterx_literal_get_value(qpair);

  const gchar *pair;
  gsize len;
  if (!filterx_object_extract_string_ref(quote_pair, &pair, &len))
    {
      filterx_object_unref(quote_pair);
      goto error;
    }

  if (len != 1 && len != 2)
    {
      filterx_object_unref(quote_pair);
      *error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_QUOTE_PAIRS" elements must be 1 or 2 characters long";
      return FALSE;
    }

  if (len == 1)
    {
      g_string_append_c(quotes, pair[0]);
      g_string_append_c(quotes, pair[0]);
    }
  else
    g_string_append_len(quotes, pair, len);

  filterx_object_unref(quote_pair);

  return TRUE;

error:
  *error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_QUOTE_PAIRS" must be a literal string array";
  return FALSE;
}

static gboolean
_extract_opts(FilterXFunctionParseCSV *self, FilterXFunctionArgs *args, GError **error)
{
  guint32 opt_flags = self->options.flags;

  const gchar *error_str = "";
  gboolean exists;
  gsize len;
  const gchar *value;
  gboolean flag_err = FALSE;
  gboolean flag_val = FALSE;

  value = filterx_function_args_get_named_literal_string(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER, &len, &exists);
  if (exists)
    {
      if (len < 1 && !self->string_delimiters)
        {
          error_str = FILTERX_FUNC_PARSE_ERR_EMPTY_DELIMITER;
          goto error;
        }
      if (!value)
        {
          error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_DELIMITER " must be a string literal";
          goto error;
        }
      csv_scanner_options_set_delimiters(&self->options, value);
    }

  value = filterx_function_args_get_named_literal_string(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_DIALECT, &len, &exists);
  if (exists)
    {
      if (len < 1)
        {
          error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_DIALECT " can not be empty";
          goto error;
        }
      if (!value)
        {
          error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_DIALECT " must be a string literal";
          goto error;
        }
      CSVScannerDialect dialect = csv_parser_lookup_dialect(value);
      if (dialect == -1)
        {
          error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_DIALECT " argument must be one of: [" \
                      "escape-none, " \
                      "escape-backslash, " \
                      "escape-backslash-with-sequences, " \
                      "escape-double-char]";
          goto error;
        }
      csv_scanner_options_set_dialect(&self->options, dialect);
    }

  flag_val = filterx_function_args_get_named_literal_boolean(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_GREEDY, &exists,
                                                             &flag_err);
  if (exists)
    {

      if (flag_err)
        {
          error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_GREEDY " argument evaluation error";
          goto error;
        }

      if (flag_val)
        opt_flags |= CSV_SCANNER_GREEDY;
      else
        opt_flags &= ~CSV_SCANNER_GREEDY;
    }

  flag_val = filterx_function_args_get_named_literal_boolean(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRIP_WHITESPACE,
                                                             &exists,
                                                             &flag_err);
  if (!exists)
    flag_val = filterx_function_args_get_named_literal_boolean(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRIP_WHITESPACES,
                                                               &exists,
                                                               &flag_err);
  if (exists)
    {

      if (flag_err)
        {
          error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_STRIP_WHITESPACE " argument evaluation error";
          goto error;
        }

      if (flag_val)
        opt_flags |= CSV_SCANNER_STRIP_WHITESPACE;
      else
        opt_flags &= ~CSV_SCANNER_STRIP_WHITESPACE;
    }

  csv_scanner_options_set_flags(&self->options, opt_flags);

  FilterXExpr *quote_pairs = filterx_function_args_get_named_expr(args, FILTERX_FUNC_PARSE_CSV_ARG_NAME_QUOTE_PAIRS);
  if (quote_pairs)
    {
      if (!filterx_expr_is_literal_list(quote_pairs))
        {
          error_str = FILTERX_FUNC_PARSE_CSV_ARG_NAME_QUOTE_PAIRS" must be a literal string array";
          goto error;
        }

      ScratchBuffersMarker m;
      GString *quotes = scratch_buffers_alloc_and_mark(&m);
      gpointer user_data[] = { quotes, &error_str };
      if (!filterx_literal_list_foreach(quote_pairs, _set_quote_pair, user_data))
        {
          scratch_buffers_reclaim_marked(m);
          filterx_expr_unref(quote_pairs);
          goto error;
        }

      csv_scanner_options_set_quote_pairs(&self->options, quotes->str);
      scratch_buffers_reclaim_marked(m);
      filterx_expr_unref(quote_pairs);
    }

  return TRUE;
error:
  g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
              "%s. %s", error_str, FILTERX_FUNC_PARSE_CSV_USAGE);
  return FALSE;
}

static gboolean
_extract_args(FilterXFunctionParseCSV *self, FilterXFunctionArgs *args, GError **error)
{
  gsize args_len = filterx_function_args_len(args);
  if (args_len != 1)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "invalid number of arguments. " FILTERX_FUNC_PARSE_CSV_USAGE);
      return FALSE;
    }

  self->msg = _extract_msg_expr(args, error);
  if (!self->msg)
    return FALSE;

  self->columns = _extract_columns_expr(args, error);
  self->string_delimiters = _extract_stringdelimiters_expr(args, error);

  if (!_extract_opts(self, args, error))
    return FALSE;

  return TRUE;
}

static gboolean
_parse_csv_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXFunctionParseCSV *self = (FilterXFunctionParseCSV *) s;

  FilterXExpr **exprs[] = { &self->msg, &self->columns, &self->string_delimiters };

  for (gsize i = 0; i < G_N_ELEMENTS(exprs); i++)
    {
      if (!filterx_expr_visit(s, exprs[i], f, user_data))
        return FALSE;
    }

  return TRUE;
}

FilterXExpr *
filterx_function_parse_csv_new(FilterXFunctionArgs *args, GError **error)
{
  FilterXFunctionParseCSV *self = filterx_expr_alloc(FilterXFunctionParseCSV);

  filterx_function_init_instance(&self->super, "parse_csv", FXE_READ);
  self->super.super.eval = _eval_parse_csv;
  self->super.super.walk_children = _parse_csv_walk;
  self->super.super.free_fn = _free;
  csv_scanner_options_set_delimiters(&self->options, ",");
  csv_scanner_options_set_quote_pairs(&self->options, "\"\"''");
  csv_scanner_options_set_dialect(&self->options, CSV_SCANNER_ESCAPE_NONE);

  if (!_extract_args(self, args, error) ||
      !filterx_function_args_check(args, error))
    goto error;

  filterx_function_args_free(args);
  return &self->super.super;

error:
  filterx_function_args_free(args);
  filterx_expr_unref(&self->super.super);
  return NULL;
}

FILTERX_FUNCTION(parse_csv, filterx_function_parse_csv_new);
