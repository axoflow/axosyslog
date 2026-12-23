/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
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

#ifndef FUZZ_LITERAL_H_INCLUDED
#define FUZZ_LITERAL_H_INCLUDED

#include "filterx/filterx-eval.h"
#include "filterx/filterx-env.h"
#include "filterx/expr-literal.h"
#include "filterx/object-string.h"
#include "filterx/json-repr.h"
#include "str-utils.h"

/*
 * A literal is frozen into an environment: in a configuration, into that of
 * the configuration, at compile time.  A harness builds its literals while
 * it runs, so each input gets an environment of its own.  The literals are
 * built in a restricted context on it, as a configuration builds them, and
 * released together with it.
 */
static FilterXEnvironment *fuzz_literal_env;

static inline void
fuzz_literals_begin(void)
{
  fuzz_literal_env = filterx_env_new();
}

/* Once every expression holding a literal of the input is freed.  A build
 * that failed (e.g. JSON with trailing garbage) leaves objects that were
 * never frozen in the weak refs of the environment: allocated where
 * allocations are shared, they are released in such a context too. */
static inline void
fuzz_literals_end(void)
{
  FilterXEvalContext release_context;

  filterx_eval_begin_restricted_context(&release_context, fuzz_literal_env);
  g_clear_pointer(&fuzz_literal_env, filterx_env_unref);
  filterx_eval_end_restricted_context(&release_context);
}

static inline FilterXExpr *
fuzz_string_literal_new(const gchar *value, gssize value_len)
{
  FilterXEvalContext build_context;

  filterx_eval_begin_restricted_context(&build_context, fuzz_literal_env);
  FilterXExpr *literal = filterx_literal_new(filterx_string_new(value, value_len));
  filterx_eval_end_restricted_context(&build_context);

  /* deduplication may replace the string, but only with an identical one */
  FilterXObject *object = filterx_literal_get_value(literal);
  gsize object_len;
  const gchar *object_value = filterx_string_get_value_ref(object, &object_len);
  g_assert(strn_eq_strn(object_value, object_len, value, value_len < 0 ? strlen(value) : value_len));
  filterx_object_unref(object);
  return literal;
}

/* NULL if @json does not parse */
static inline FilterXExpr *
fuzz_json_literal_new(const gchar *json, gssize json_len)
{
  FilterXEvalContext build_context;
  FilterXExpr *literal = NULL;
  GError *error = NULL;

  filterx_eval_begin_restricted_context(&build_context, fuzz_literal_env);
  FilterXObject *object = filterx_object_from_json(json, json_len, &error);
  if (object)
    literal = filterx_literal_new(object);
  filterx_eval_end_restricted_context(&build_context);

  g_clear_error(&error);
  return literal;
}

#endif
