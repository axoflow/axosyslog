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

#include "filterx/filterx-metrics-labels.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-literal-container.h"
#include "filterx/object-string.h"
#include "stats/stats-cluster.h"
#include "metrics/dyn-metrics-cache.h"
#include "scratch-buffers.h"
#include "apphook.h"

Test(filterx_metrics_labels, null_labels)
{
  FilterXMetricsLabels *metrics_labels = filterx_metrics_labels_new(NULL);
  cr_assert(not(zero(ptr, metrics_labels)));

  filterx_metrics_labels_optimize(metrics_labels);
  cr_assert(filterx_metrics_labels_init(metrics_labels, configuration));

  cr_assert(filterx_metrics_labels_is_const(metrics_labels));

  DynMetricsStore *store = dyn_metrics_cache();

  StatsClusterLabel *sc_labels;
  gsize len;
  FilterXObject *owner;
  cr_assert(filterx_metrics_labels_format(metrics_labels, store, &sc_labels, &len, NULL, &owner));
  cr_assert_null(owner);
  cr_assert(eq(sz, len, 0));

  filterx_metrics_labels_deinit(metrics_labels, configuration);
  filterx_metrics_labels_free(metrics_labels);
}

Test(filterx_metrics_labels, const_literal_generator_empty_labels)
{
  FilterXExpr *labels_expr = filterx_literal_dict_new(NULL);
  FilterXMetricsLabels *metrics_labels = filterx_metrics_labels_new(labels_expr);
  filterx_expr_unref(labels_expr);
  cr_assert(not(zero(ptr, metrics_labels)));

  filterx_metrics_labels_optimize(metrics_labels);
  cr_assert(filterx_metrics_labels_init(metrics_labels, configuration));

  cr_assert(filterx_metrics_labels_is_const(metrics_labels));

  DynMetricsStore *store = dyn_metrics_cache();

  StatsClusterLabel *sc_labels;
  gsize len;
  FilterXObject *owner;
  cr_assert(filterx_metrics_labels_format(metrics_labels, store, &sc_labels, &len, NULL, &owner));
  cr_assert_null(owner);
  cr_assert(eq(sz, len, 0));

  filterx_metrics_labels_deinit(metrics_labels, configuration);
  filterx_metrics_labels_free(metrics_labels);
}

Test(filterx_metrics_labels, non_literal_empty_labels)
{
  FilterXExpr *labels_expr = filterx_object_expr_new(filterx_test_dict_new());
  FilterXMetricsLabels *metrics_labels = filterx_metrics_labels_new(labels_expr);
  filterx_expr_unref(labels_expr);
  cr_assert(not(zero(ptr, metrics_labels)));

  filterx_metrics_labels_optimize(metrics_labels);
  cr_assert(filterx_metrics_labels_init(metrics_labels, configuration));

  cr_assert(not(filterx_metrics_labels_is_const(metrics_labels)));

  DynMetricsStore *store = dyn_metrics_cache();

  StatsClusterLabel *sc_labels;
  gsize len;
  FilterXObject *owner;
  cr_assert(filterx_metrics_labels_format(metrics_labels, store, &sc_labels, &len, NULL, &owner));
  cr_assert_null(owner);
  cr_assert(eq(sz, len, 0));

  filterx_metrics_labels_deinit(metrics_labels, configuration);
  filterx_metrics_labels_free(metrics_labels);
}

Test(filterx_metrics_labels, const_literal_generator_labels)
{
  FilterXExpr *labels_expr = filterx_literal_dict_of(
                               filterx_literal_new(filterx_string_new("foo", -1)), filterx_literal_new(filterx_string_new("foovalue", -1)),
                               filterx_literal_new(filterx_string_new("bar", -1)), filterx_literal_new(filterx_string_new("barvalue", -1)),
                               NULL);

  FilterXMetricsLabels *metrics_labels = filterx_metrics_labels_new(labels_expr);
  filterx_expr_unref(labels_expr);
  cr_assert(not(zero(ptr, metrics_labels)));

  filterx_metrics_labels_optimize(metrics_labels);
  cr_assert(filterx_metrics_labels_init(metrics_labels, configuration));

  cr_assert(filterx_metrics_labels_is_const(metrics_labels));

  DynMetricsStore *store = dyn_metrics_cache();

  StatsClusterLabel *sc_labels;
  gsize len;
  FilterXObject *owner;
  cr_assert(filterx_metrics_labels_format(metrics_labels, store, &sc_labels, &len, NULL, &owner));
  cr_assert_null(owner);
  cr_assert(eq(sz, len, 2));

  cr_assert(eq(str, sc_labels[0].name, "bar"));
  cr_assert(eq(str, sc_labels[0].value, "barvalue"));
  cr_assert(eq(str, sc_labels[1].name, "foo"));
  cr_assert(eq(str, sc_labels[1].value, "foovalue"));

  filterx_metrics_labels_deinit(metrics_labels, configuration);
  filterx_metrics_labels_free(metrics_labels);
}

Test(filterx_metrics_labels, non_const_literal_generator_labels)
{
  FilterXExpr *labels_expr = filterx_literal_dict_of(
                               filterx_literal_new(filterx_string_new("foo", -1)), filterx_object_expr_new(filterx_string_new("foovalue", -1)),
                               filterx_literal_new(filterx_string_new("bar", -1)), filterx_literal_new(filterx_string_new("barvalue", -1)),
                               NULL);

  FilterXMetricsLabels *metrics_labels = filterx_metrics_labels_new(labels_expr);
  filterx_expr_unref(labels_expr);
  cr_assert(not(zero(ptr, metrics_labels)));

  filterx_metrics_labels_optimize(metrics_labels);
  cr_assert(filterx_metrics_labels_init(metrics_labels, configuration));

  cr_assert(not(filterx_metrics_labels_is_const(metrics_labels)));

  DynMetricsStore *store = dyn_metrics_cache();

  StatsClusterLabel *sc_labels;
  gsize len;
  FilterXObject *owner;
  cr_assert(filterx_metrics_labels_format(metrics_labels, store, &sc_labels, &len, NULL, &owner));
  cr_assert_null(owner);
  cr_assert(eq(sz, len, 2));

  cr_assert(eq(str, sc_labels[0].name, "bar"));
  cr_assert(eq(str, sc_labels[0].value, "barvalue"));
  cr_assert(eq(str, sc_labels[1].name, "foo"));
  cr_assert(eq(str, sc_labels[1].value, "foovalue"));

  filterx_metrics_labels_deinit(metrics_labels, configuration);
  filterx_metrics_labels_free(metrics_labels);
}

Test(filterx_metrics_labels, non_literal_key_in_literal_generator_labels)
{
  FilterXExpr *labels_expr = filterx_literal_dict_of(
                               filterx_object_expr_new(filterx_string_new("foo", -1)), filterx_literal_new(filterx_string_new("foovalue", -1)),
                               NULL);

  FilterXMetricsLabels *metrics_labels = filterx_metrics_labels_new(labels_expr);
  filterx_expr_unref(labels_expr);
  cr_assert(zero(ptr, metrics_labels));
}

static void
_assert_label_keeps_nul_bytes(FilterXExpr *labels_expr, gboolean is_const)
{
  FilterXMetricsLabels *metrics_labels = filterx_metrics_labels_new(labels_expr);
  filterx_expr_unref(labels_expr);
  cr_assert(not(zero(ptr, metrics_labels)));

  filterx_metrics_labels_optimize(metrics_labels);
  cr_assert(filterx_metrics_labels_init(metrics_labels, configuration));
  cr_assert(eq(int, filterx_metrics_labels_is_const(metrics_labels), is_const));

  StatsClusterLabel *sc_labels;
  gsize len;
  FilterXObject *owner;
  cr_assert(filterx_metrics_labels_format(metrics_labels, dyn_metrics_cache(), &sc_labels, &len, NULL, &owner));
  cr_assert_null(owner);
  cr_assert(eq(sz, len, 1));

  cr_assert(eq(str, sc_labels[0].name, "foo"));
  cr_assert(eq(u32, sc_labels[0].value_len, 7));
  cr_assert(eq(int, memcmp(sc_labels[0].value, "\0foo\0ba", 7), 0));

  filterx_metrics_labels_deinit(metrics_labels, configuration);
  filterx_metrics_labels_free(metrics_labels);
}

Test(filterx_metrics_labels, label_values_keep_nul_bytes)
{
  _assert_label_keeps_nul_bytes(filterx_literal_dict_of(
                                  filterx_literal_new(filterx_string_new("foo", -1)),
                                  filterx_literal_new(filterx_string_new("\0foo\0ba", 7)),
                                  NULL), TRUE);

  _assert_label_keeps_nul_bytes(filterx_literal_dict_of(
                                  filterx_literal_new(filterx_string_new("foo", -1)),
                                  filterx_object_expr_new(filterx_string_new("\0foo\0ba", 7)),
                                  NULL), FALSE);

  FilterXObject *dict = filterx_test_dict_new();
  FilterXObject *key = filterx_string_new("foo", -1);
  FilterXObject *value = filterx_string_new("\0foo\0ba", 7);
  cr_assert(filterx_object_set_subscript(dict, key, &value));
  filterx_object_unref(value);
  filterx_object_unref(key);
  _assert_label_keeps_nul_bytes(filterx_object_expr_new(dict), FALSE);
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
  deinit_libtest_filterx();
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(filterx_metrics_labels, .init = setup, .fini = teardown);
