/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2024 Attila Szakacs <attila.szakacs@axoflow.com>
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

#include "filterx/func-flatten.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/json-repr.h"
#include "filterx/expr-literal.h"
#include "filterx/filterx-config.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-private.h"

#include "apphook.h"
#include "cfg.h"
#include "scratch-buffers.h"
#include "tls-support.h"

static void
_assert_flatten_init_fail(GList *args)
{
  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_flatten_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, func));
  cr_assert(not(zero(ptr, err)));
  g_error_free(err);
}

static void
_assert_flatten(GList *args, const gchar *expected_repr)
{
  FilterXExpr *modifiable_object_expr = filterx_expr_ref(((FilterXFunctionArg *) args->data)->value);

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_flatten_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);
  cr_assert(not(zero(ptr, obj)));
  gboolean success;
  cr_assert(filterx_boolean_unwrap(obj, &success));
  cr_assert(success);

  FilterXObject *modifiable_object = init_and_eval_expr(modifiable_object_expr);
  cr_assert(not(zero(ptr, modifiable_object)));

  assert_object_repr_equals(modifiable_object, expected_repr);

  filterx_object_unref(obj);
  filterx_expr_unref(func);
  filterx_object_unref(modifiable_object);
  filterx_expr_unref(modifiable_object_expr);
}

TLS_BLOCK_START
{
  /* the dict that the next call on this thread flattens */
  FilterXObject *current_dict;
}
TLS_BLOCK_END;

#define current_dict __tls_deref(current_dict)

static FilterXObject *
_get_current_dict(FilterXExpr *s, FilterXObject *args[], gsize args_len)
{
  return filterx_object_ref(current_dict);
}

static FilterXExpr *
_create_flatten_of_current_dict(const gchar *separator)
{
  FilterXExpr *dict_expr = filterx_simple_function_new("current_dict", filterx_function_args_new(NULL, NULL),
                                                       _get_current_dict, NULL);

  GList *args = g_list_append(NULL, filterx_function_arg_new(NULL, dict_expr));
  args = g_list_append(args, filterx_function_arg_new("separator",
                                                      filterx_literal_new(filterx_string_new(separator, -1))));

  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_flatten_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, err));
  cr_assert(filterx_expr_init(func, configuration));
  return func;
}

static void
_free_flatten(FilterXExpr *func)
{
  filterx_expr_deinit(func, configuration);
  filterx_expr_unref(func);
}

/* a literal dict, with the keys frozen into the configuration */
static FilterXObject *
_create_literal(const gchar *json)
{
  FilterXObject *literal = filterx_object_from_json(json, -1, NULL);
  cr_assert(not(zero(ptr, literal)));
  filterx_config_freeze_object(configuration, &literal);
  return literal;
}

/* returns the flattened copy of @dict */
static FilterXObject *
_flatten(FilterXExpr *func, FilterXObject *dict)
{
  current_dict = filterx_object_cow_fork2(filterx_object_ref(dict), NULL);
  FilterXObject *result = filterx_expr_eval(func);
  cr_assert(not(zero(ptr, result)));
  filterx_object_unref(result);

  FilterXObject *flattened = current_dict;
  current_dict = NULL;
  return flattened;
}

static void
_assert_flattens_to(FilterXExpr *func, FilterXObject *dict, const gchar *expected_json)
{
  FilterXObject *flattened = _flatten(func, dict);
  assert_object_json_equals(flattened, expected_json);
  filterx_object_unref(flattened);
}

Test(filterx_func_flatten, invalid_args)
{
  GList *args = NULL;

  /* no args */
  _assert_flatten_init_fail(NULL);

  /* non-literal separator */
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new("separator",
                                                      filterx_object_expr_new(filterx_boolean_new(TRUE))));
  _assert_flatten_init_fail(args);
  args = NULL;

  /* literal non-string separator */
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new("separator",
                                                      filterx_literal_new(filterx_integer_new(42))));
  _assert_flatten_init_fail(args);
  args = NULL;

  /* too many args */
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_test_dict_new())));
  args = g_list_append(args, filterx_function_arg_new(NULL, filterx_literal_new(filterx_string_new("", -1))));
  _assert_flatten_init_fail(args);
  args = NULL;
}

Test(filterx_func_flatten, default_separator)
{
  const gchar *input =
    "{\"top_level_field\":42,\"top_level_dict\":{\"inner_field\":1337,\"inner_dict\":{\"inner_inner_field\":1}}}";
  GList *args = g_list_append(NULL, filterx_function_arg_new(NULL,
                                                             filterx_object_expr_new(filterx_object_from_json(input, -1, NULL))));
  _assert_flatten(args,
                  "{\"top_level_field\":42,\"top_level_dict.inner_field\":1337,\"top_level_dict.inner_dict.inner_inner_field\":1}");
}

Test(filterx_func_flatten, custom_separator)
{
  const gchar *input =
    "{\"top_level_field\":42,\"top_level_dict\":{\"inner_field\":1337,\"inner_dict\":{\"inner_inner_field\":1}}}";
  GList *args = g_list_append(NULL, filterx_function_arg_new(NULL,
                                                             filterx_object_expr_new(filterx_object_from_json(input, -1, NULL))));
  args = g_list_append(args, filterx_function_arg_new("separator", filterx_literal_new(filterx_string_new("->", -1))));
  _assert_flatten(args,
                  "{\"top_level_field\":42,\"top_level_dict->inner_field\":1337,\"top_level_dict->inner_dict->inner_inner_field\":1}");
}

static void
_assert_json_flattens_to(FilterXExpr *func, const gchar *json, const gchar *expected_json)
{
  FilterXObject *parsed = filterx_object_from_json(json, -1, NULL);
  _assert_flattens_to(func, parsed, expected_json);
  filterx_object_unref(parsed);

  _assert_flattens_to(func, _create_literal(json), expected_json);
}

Test(filterx_func_flatten, joined_key_is_escaped_in_json_if_any_part_of_it_needs_it)
{
  FilterXExpr *func = _create_flatten_of_current_dict(".");
  _assert_json_flattens_to(func, "{\"a\\\"b\":{\"c\":1}}", "{\"a\\\"b.c\":1}");
  _assert_json_flattens_to(func, "{\"a\":{\"b\\\"c\":1}}", "{\"a.b\\\"c\":1}");
  _free_flatten(func);

  func = _create_flatten_of_current_dict("\"");
  _assert_json_flattens_to(func, "{\"a\":{\"b\":1}}", "{\"a\\\"b\":1}");
  _free_flatten(func);
}

Test(filterx_func_flatten, rejects_excessive_nesting)
{
  GString *input = g_string_new(NULL);
  const gint depth = 300;
  for (gint i = 0; i < depth; i++)
    g_string_append(input, "{\"a\":");
  g_string_append(input, "1");
  for (gint i = 0; i < depth; i++)
    g_string_append_c(input, '}');

  FilterXObject *dict = filterx_object_from_json(input->str, -1, NULL);
  cr_assert(not(zero(ptr, dict)));

  GList *args = g_list_append(NULL, filterx_function_arg_new(NULL, filterx_object_expr_new(dict)));
  GError *err = NULL;
  GError *args_err = NULL;
  FilterXExpr *func = filterx_function_flatten_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert(zero(ptr, err));

  FilterXObject *obj = init_and_eval_expr(func);
  cr_assert(zero(ptr, obj));

  filterx_expr_unref(func);
  g_string_free(input, TRUE);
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
  deinit_libtest_filterx();
  cfg_free(configuration);
  configuration = NULL;
  app_shutdown();
}

TestSuite(filterx_func_flatten, .init = setup, .fini = teardown);
