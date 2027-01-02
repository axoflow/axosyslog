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

#include "filterx-func-parse-cef.h"

#include "scanner/csv-scanner/csv-scanner.h"
#include "scanner/kv-scanner/kv-scanner.h"

Field cef_fields[] =
{
  { .name = "cef_version", .field_parser = event_format_parser_parse_version},
  { .name = "device_vendor"},
  { .name = "device_product"},
  { .name = "device_version"},
  { .name = "device_event_class_id"},
  { .name = "event_name"},
  { .name = "agent_severity"},
  { .name = "extensions", .field_parser = event_format_parser_parse_extensions},
};

Config cef_cfg =
{
  .signature = "CEF",
  .drop_newlines = TRUE,
  .header = {
    .num_fields = 8,
    .delimiters = "|",
    .fields = cef_fields,
  },
  .extensions = {
    .pair_separator = "  ",
    .value_separator = '=',
    .escape_pair_separator = FALSE,
    .escape_value_separator = TRUE,
  },
};

typedef struct FilterXFunctionParseCEF_
{
  FilterXFunctionEventFormatParser super;
} FilterXFunctionParseCEF;

FilterXExpr *
filterx_function_parse_cef_new(FilterXFunctionArgs *args, GError **err)
{
  FilterXFunctionParseCEF *self = filterx_expr_alloc(FilterXFunctionParseCEF);

  if (!filterx_function_parser_init_instance(&self->super, "parse_cef", args, &cef_cfg, err))
    goto error;

  filterx_function_args_free(args);
  return &self->super.super.super;

error:
  event_format_parser_append_error_message(err, FILTERX_FUNC_PARSE_CEF_USAGE);
  filterx_function_args_free(args);
  filterx_expr_unref(&self->super.super.super);
  return NULL;
}

FILTERX_FUNCTION(parse_cef, filterx_function_parse_cef_new);
