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
 *
 */

#include "filterx-func-format-csv.h"
#include "filterx/expr-literal.h"
#include "filterx/object-string.h"
#include "filterx/object-null.h"
#include "filterx/filterx-mapping.h"
#include "filterx/filterx-sequence.h"
#include "filterx/filterx-eval.h"

#include "csvparser.h"
#include "scanner/csv-scanner/csv-scanner.h"
#include "str-utils.h"
#include "swar.h"
#include "scratch-buffers.h"
#include "utf8utils.h"

#define FILTERX_FUNC_FORMAT_CSV_USAGE "Usage: format_csv({list or dict}, [" \
  FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS"={list}," \
  FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DELIMITER"={string literal}," \
  FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DIALECT"={string literal}," \
  FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DEFAULT_VALUE"={string literal}])"

typedef struct FilterXFunctionFormatCSV_
{
  FilterXFunction super;
  FilterXExpr *input;
  gchar delimiter;
  /* without a dialect, values are quoted only if they contain the delimiter */
  gboolean dialect_set;
  CSVScannerDialect dialect;
  /* the bytes that make a value quoted, see _init_needs_quoting(): up to four bytes and every byte below a limit, as
   * swar_broadcast() has them; needs_quoting[] has the same bytes for the tail shorter than a word */
  guint64 quoted_bytes[4];
  guint64 quoted_below;
  guint8 needs_quoting[256];
  FilterXExpr *columns;
  FilterXObject *default_value;
} FilterXFunctionFormatCSV;

/* the bytes parse_csv() with the same dialect needs a value quoted for to read it back */
static void
_init_needs_quoting(FilterXFunctionFormatCSV *self)
{
  const gchar *quoted = "";
  guchar quoted_below = 0;

  if (self->dialect_set)
    {
      switch (self->dialect)
        {
        case CSV_SCANNER_ESCAPE_DOUBLE_CHAR:
          quoted = "\"\r\n";
          break;
        case CSV_SCANNER_ESCAPE_BACKSLASH:
          quoted = "\"\\";
          break;
        case CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES:
          quoted = "\"\\";
          quoted_below = 0x20;
          break;
        default:
          break;
        }
    }

  /* the delimiter also fills the slots the dialect leaves unused */
  guchar bytes[G_N_ELEMENTS(self->quoted_bytes)];
  g_assert(strlen(quoted) < G_N_ELEMENTS(bytes));
  memset(bytes, self->delimiter, sizeof(bytes));
  memcpy(bytes + 1, quoted, strlen(quoted));

  for (gsize i = 0; i < G_N_ELEMENTS(bytes); i++)
    {
      self->quoted_bytes[i] = swar_broadcast(bytes[i]);
      self->needs_quoting[bytes[i]] = TRUE;
    }
  self->quoted_below = swar_broadcast(quoted_below);
  for (gint c = 0; c < quoted_below; c++)
    self->needs_quoting[c] = TRUE;
}

static gboolean
_needs_quoting(FilterXFunctionFormatCSV *self, const gchar *value, gsize value_len)
{
  if (!self->dialect_set)
    return memchr(value, self->delimiter, value_len) != NULL;

  /* parse_csv() takes a leading apostrophe as an opening quote, as its default quote_pairs are "" and '' */
  if (value_len > 0 && value[0] == '\'')
    return TRUE;

  /* in locals, as gcc would load them from self for every word */
  const guint64 quoted0 = self->quoted_bytes[0], quoted1 = self->quoted_bytes[1];
  const guint64 quoted2 = self->quoted_bytes[2], quoted3 = self->quoted_bytes[3];
  const guint64 quoted_below = self->quoted_below;

  gsize i = 0;
  for (; i + sizeof(guint64) <= value_len; i += sizeof(guint64))
    {
      guint64 word = swar_load(value + i);

      if (swar_equal_bytes(word, quoted0) | swar_equal_bytes(word, quoted1) |
          swar_equal_bytes(word, quoted2) | swar_equal_bytes(word, quoted3) |
          swar_less_bytes(word, quoted_below))
        return TRUE;
    }
  for (; i < value_len; i++)
    {
      if (self->needs_quoting[(guchar) value[i]])
        return TRUE;
    }
  return FALSE;
}

/* writes every byte of value that is a quote (or a backslash) as escape_char followed by the byte */
static void
_append_with_escape_char(GString *buffer, const gchar *value, gsize value_len, gchar escape_char,
                         gboolean escape_backslash)
{
  const gchar *end = value + value_len;

  while (value < end)
    {
      const gchar *special = value;
      while (special < end && *special != '"' && !(escape_backslash && *special == '\\'))
        special++;

      g_string_append_len(buffer, value, special - value);
      if (special == end)
        break;
      g_string_append_c(buffer, escape_char);
      g_string_append_c(buffer, *special);
      value = special + 1;
    }
}

static void
_append_escaped(FilterXFunctionFormatCSV *self, GString *buffer, const gchar *value, gsize value_len)
{
  if (!self->dialect_set)
    {
      append_unsafe_utf8_as_escaped_binary(buffer, value, value_len, AUTF8_UNSAFE_QUOTE);
      return;
    }

  switch (self->dialect)
    {
    case CSV_SCANNER_ESCAPE_DOUBLE_CHAR:
      _append_with_escape_char(buffer, value, value_len, '"', FALSE);
      break;
    case CSV_SCANNER_ESCAPE_BACKSLASH:
      _append_with_escape_char(buffer, value, value_len, '\\', TRUE);
      break;
    case CSV_SCANNER_ESCAPE_BACKSLASH_WITH_SEQUENCES:
      append_unsafe_utf8_as_escaped_binary(buffer, value, value_len, AUTF8_UNSAFE_QUOTE);
      break;
    default:
      /* escape-none: a quote in the value can not be represented */
      g_string_append_len(buffer, value, value_len);
      break;
    }
}

static gboolean
_append_to_buffer(FilterXObject *key, FilterXObject *value, gpointer user_data)
{
  FilterXFunctionFormatCSV *self = ((gpointer *) user_data)[0];
  GString *buffer = ((gpointer *) user_data)[1];

  if (!value)
    value = self->default_value;

  if (buffer->len)
    g_string_append_c(buffer, self->delimiter);

  gsize len_before_value = buffer->len;
  if (!filterx_object_str_append(value, buffer))
    {
      filterx_eval_push_error_static_info("Failed to evaluate format_csv()",
                                          "str_append() method failed");
      return FALSE;
    }

  if (_needs_quoting(self, buffer->str + len_before_value, buffer->len - len_before_value))
    {
      ScratchBuffersMarker marker;
      GString *value_buffer = scratch_buffers_alloc_and_mark(&marker);

      g_string_assign_len(value_buffer, buffer->str + len_before_value, buffer->len - len_before_value);
      g_string_truncate(buffer, len_before_value);
      g_string_append_c(buffer, '"');
      _append_escaped(self, buffer, value_buffer->str, value_buffer->len);
      g_string_append_c(buffer, '"');

      scratch_buffers_reclaim_marked(marker);
    }

  return TRUE;
}

static gboolean
_handle_list_input(FilterXFunctionFormatCSV *self, FilterXObject *csv_data, GString *formatted)
{
  guint64 size;
  if (!filterx_object_len(csv_data, &size))
    {
      filterx_eval_push_error_static_info("Failed to evaluate format_csv()", "len() method failed");
      return FALSE;
    }

  gpointer user_data[] = { self, formatted };
  gboolean success = TRUE;
  for (guint64 i = 0; i < size && success; i++)
    {
      FilterXObject *elt = filterx_sequence_get_subscript(csv_data, i);
      success = _append_to_buffer(NULL, elt, user_data);
      filterx_object_unref(elt);
    }
  return success;
}

static gboolean
_handle_dict_input(FilterXFunctionFormatCSV *self, FilterXObject *csv_data, GString *formatted)
{
  gpointer user_data[] = { self, formatted };
  guint64 size;
  if (self->columns)
    {
      FilterXObject *cols = filterx_expr_eval(self->columns);
      FilterXObject *cols_unwrapped = filterx_ref_unwrap_ro(cols);
      if (!cols || !filterx_object_is_type(cols_unwrapped, &FILTERX_TYPE_NAME(sequence)) || !filterx_object_len(cols, &size))
        {
          filterx_object_unref(cols);
          filterx_eval_push_error_info_printf("Failed to evaluate format_csv()",
                                              "Columns must be a list, got: %s. " FILTERX_FUNC_FORMAT_CSV_USAGE,
                                              filterx_object_get_type_name(cols));
          return FALSE;
        }

      gboolean success = TRUE;
      for (guint64 i = 0; i < size && success; i++)
        {
          FilterXObject *col = filterx_sequence_get_subscript(cols_unwrapped, i);
          FilterXObject *elt = filterx_object_get_subscript(csv_data, col);
          success = _append_to_buffer(col, elt, user_data);
          filterx_object_unref(col);
          filterx_object_unref(elt);
        }
      filterx_object_unref(cols);
      return success;
    }
  else
    return filterx_object_iter(csv_data, _append_to_buffer, user_data);
}

static FilterXObject *
_eval(FilterXExpr *s)
{
  FilterXFunctionFormatCSV *self = (FilterXFunctionFormatCSV *) s;

  FilterXObject *csv_data = filterx_expr_eval_typed(self->input);
  if (!csv_data)
    {
      return NULL;
    }

  gboolean success = FALSE;
  GString *formatted = scratch_buffers_alloc();

  FilterXObject *csv_data_unwrapped = filterx_ref_unwrap_ro(csv_data);
  if (filterx_object_is_type(csv_data_unwrapped, &FILTERX_TYPE_NAME(sequence)))
    success = _handle_list_input(self, csv_data_unwrapped, formatted);
  else if (filterx_object_is_type(csv_data_unwrapped, &FILTERX_TYPE_NAME(mapping)))
    success = _handle_dict_input(self, csv_data_unwrapped, formatted);
  else
    {
      filterx_eval_push_error_info_printf("Failed to evaluate format_csv()",
                                          "Object must be a dict or list, got: %s. " FILTERX_FUNC_FORMAT_CSV_USAGE,
                                          filterx_object_get_type_name(csv_data));
    }

  filterx_object_unref(csv_data);
  return success ? filterx_string_new(formatted->str, formatted->len) : NULL;
}

static void
_free(FilterXExpr *s)
{
  FilterXFunctionFormatCSV *self = (FilterXFunctionFormatCSV *) s;

  filterx_object_unref(self->default_value);
  filterx_expr_unref(self->input);
  filterx_expr_unref(self->columns);
  filterx_function_free_method(&self->super);
}

static FilterXExpr *
_extract_columns_expr(FilterXFunctionArgs *args, GError **error)
{
  return filterx_function_args_get_named_expr(args, FILTERX_FUNC_FORMAT_CSV_ARG_NAME_COLUMNS);
}

static gboolean
_extract_delimiter_arg(FilterXFunctionFormatCSV *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists;
  gsize delimiter_len;
  const gchar *delimiter = filterx_function_args_get_named_literal_string(args,
                           FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DELIMITER,
                           &delimiter_len, &exists);
  if (!exists)
    return TRUE;

  if (!delimiter)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "delimiter must be a string literal. " FILTERX_FUNC_FORMAT_CSV_USAGE);
      return FALSE;
    }

  if (delimiter_len != 1)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "delimiter must be a single character. " FILTERX_FUNC_FORMAT_CSV_USAGE);
      return FALSE;
    }

  self->delimiter = delimiter[0];
  return TRUE;
}

static gboolean
_extract_dialect_arg(FilterXFunctionFormatCSV *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists;
  gsize dialect_len;
  const gchar *dialect = filterx_function_args_get_named_literal_string(args,
                         FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DIALECT,
                         &dialect_len, &exists);
  if (!exists)
    return TRUE;

  gint value = dialect ? csv_parser_lookup_dialect(dialect) : -1;
  if (value < 0)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "dialect must be one of: [escape-none, escape-backslash, escape-backslash-with-sequences, "
                  "escape-double-char]. " FILTERX_FUNC_FORMAT_CSV_USAGE);
      return FALSE;
    }

  self->dialect = value;
  self->dialect_set = TRUE;
  return TRUE;
}

static gboolean
_extract_default_value_arg(FilterXFunctionFormatCSV *self, FilterXFunctionArgs *args, GError **error)
{
  gboolean exists;
  FilterXObject *default_value = filterx_function_args_get_named_literal_object(args,
                                 FILTERX_FUNC_FORMAT_CSV_ARG_NAME_DEFAULT_VALUE, &exists);

  if (!exists)
    return TRUE;

  if (!default_value || !filterx_object_is_type(default_value, &FILTERX_TYPE_NAME(string)))
    {
      filterx_object_unref(default_value);
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "default_value must be a string literal. " FILTERX_FUNC_FORMAT_CSV_USAGE);
      return FALSE;
    }

  filterx_object_unref(self->default_value);
  self->default_value = default_value;

  return TRUE;
}

static gboolean
_extract_arguments(FilterXFunctionFormatCSV *self, FilterXFunctionArgs *args, GError **error)
{
  gsize args_len = filterx_function_args_len(args);
  if (args_len != 1)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "invalid number of arguments. " FILTERX_FUNC_FORMAT_CSV_USAGE);
      return FALSE;
    }

  self->input = filterx_function_args_get_expr(args, 0);
  if (!self->input)
    {
      g_set_error(error, FILTERX_FUNCTION_ERROR, FILTERX_FUNCTION_ERROR_CTOR_FAIL,
                  "input must be set. " FILTERX_FUNC_FORMAT_CSV_USAGE);
      return FALSE;
    }

  if (!_extract_delimiter_arg(self, args, error))
    return FALSE;

  if (!_extract_dialect_arg(self, args, error))
    return FALSE;

  if (!_extract_default_value_arg(self, args, error))
    return FALSE;

  self->columns = _extract_columns_expr(args, error);

  return TRUE;
}

static gboolean
_format_csv_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXFunctionFormatCSV *self = (FilterXFunctionFormatCSV *) s;

  FilterXExpr **exprs[] = { &self->input, &self->columns };

  for (gsize i = 0; i < G_N_ELEMENTS(exprs); i++)
    {
      if (!filterx_expr_visit(s, exprs[i], f, user_data))
        return FALSE;
    }

  return TRUE;
}

FilterXExpr *
filterx_function_format_csv_new(FilterXFunctionArgs *args, GError **error)
{
  FilterXFunctionFormatCSV *self = g_new0(FilterXFunctionFormatCSV, 1);

  filterx_function_init_instance(&self->super, "format_csv", FXE_READ);

  self->super.super.eval = _eval;
  self->super.super.walk_children = _format_csv_walk;
  self->super.super.free_fn = _free;
  self->delimiter = ',';
  self->default_value = filterx_string_new("", -1);

  if (!_extract_arguments(self, args, error) ||
      !filterx_function_args_check(args, error))
    goto error;
  _init_needs_quoting(self);

  filterx_function_args_free(args);
  return &self->super.super;

error:
  filterx_function_args_free(args);
  filterx_expr_unref(&self->super.super);
  return NULL;
}

FILTERX_FUNCTION(format_csv, filterx_function_format_csv_new);
