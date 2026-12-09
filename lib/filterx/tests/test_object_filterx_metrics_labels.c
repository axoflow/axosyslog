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

#include "filterx/object-metrics-labels.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-extractor.h"
#include "stats/stats-cluster.h"

#include "apphook.h"
#include "scratch-buffers.h"

static void
_set_label(FilterXObject *labels, const gchar *name, const gchar *value)
{
  FilterXObject *key = filterx_string_new(name, -1);
  FilterXObject *v = filterx_string_new(value, -1);
  cr_assert(filterx_object_set_subscript(labels, key, &v));
  filterx_object_unref(v);
  filterx_object_unref(key);
}

/* the labels are sorted */
#define _assert_labels(...) _assert_labels_at(__LINE__, __VA_ARGS__)
static void
_assert_labels_at(gint line, FilterXObject *labels, const gchar *expected[][2], gsize expected_len)
{
  gsize len;
  StatsClusterLabel *l = filterx_object_metrics_labels_get_value_ref(labels, &len);
  cr_assert(eq(sz, len, expected_len));
  for (gsize i = 0; i < len; i++)
    {
      cr_assert(eq(u32, l[i].name_len, (guint32) strlen(expected[i][0])), "line %d: name length at %zu", line, i);
      cr_assert(eq(int, memcmp(l[i].name, expected[i][0], l[i].name_len), 0), "name at %zu", i);
      cr_assert(eq(u32, l[i].value_len, (guint32) strlen(expected[i][1])), "value length at %zu", i);
      cr_assert(eq(int, memcmp(l[i].value, expected[i][1], l[i].value_len), 0), "value at %zu", i);
    }
}

static void
_assert_string_value(FilterXObject *value, const gchar *expected)
{
  const gchar *str;
  gsize len;
  cr_assert(filterx_object_extract_string_ref(value, &str, &len));
  cr_assert(eq(int, len == strlen(expected) && memcmp(str, expected, len) == 0, TRUE), "expected %s", expected);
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

TestSuite(filterx_object_metrics_labels, .init = setup, .fini = teardown);

Test(filterx_object_metrics_labels, test_dedup_keeps_the_last_value_of_each_name)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  /* already sorted when dedup runs, which then only drops labels */
  _set_label(labels, "b", "1");
  _set_label(labels, "a", "2");
  _set_label(labels, "b", "3");
  _set_label(labels, "a", "4");
  _set_label(labels, "c", "5");
  _set_label(labels, "b", "6");
  _assert_labels(labels, (const gchar *[][2])
  {
    { "a", "2" }, { "a", "4" }, { "b", "1" }, { "b", "3" }, { "b", "6" }, { "c", "5" }
  }, 6);

  FilterXObject *args[] = { labels };
  FilterXObject *result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  cr_assert(filterx_boolean_get_value(result));
  filterx_object_unref(result);
  _assert_labels(labels, (const gchar *[][2])
  {
    { "a", "4" }, { "b", "6" }, { "c", "5" }
  }, 3);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_names_sharing_a_prefix_sort_by_length)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "ab", "1");
  _set_label(labels, "a", "2");
  _set_label(labels, "abc", "3");
  _set_label(labels, "a", "4");

  FilterXObject *args[] = { labels };
  FilterXObject *result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  cr_assert(filterx_boolean_get_value(result));
  filterx_object_unref(result);
  _assert_labels(labels, (const gchar *[][2])
  {
    { "a", "4" }, { "ab", "1" }, { "abc", "3" }
  }, 3);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_number_of_labels_is_limited)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  for (gint i = 0; i < FILTERX_METRICS_LABELS_MAX; i++)
    {
      gchar name[16];
      g_snprintf(name, sizeof(name), "l%d", i);
      _set_label(labels, name, "v");
    }

  FilterXObject *key = filterx_string_new("one_too_many", -1);
  FilterXObject *value = filterx_string_new("v", -1);
  cr_assert_not(filterx_object_set_subscript(labels, key, &value));
  filterx_object_unref(value);
  filterx_object_unref(key);
  filterx_eval_clear_errors();

  guint64 len;
  cr_assert(filterx_object_len(labels, &len));
  cr_assert(eq(u64, len, FILTERX_METRICS_LABELS_MAX));

  /* a name that is set again fits, each replacement leaves the old value
   * behind in objects[] */
  for (gint i = 0; i < 200; i++)
    _set_label(labels, "l0", i % 2 ? "b" : "c");

  cr_assert(filterx_object_len(labels, &len));
  cr_assert(eq(u64, len, FILTERX_METRICS_LABELS_MAX));
  key = filterx_string_new("l0", -1);
  value = filterx_object_get_subscript(labels, key);
  _assert_string_value(value, "b");
  filterx_object_unref(value);
  filterx_object_unref(key);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_duplicates_do_not_count_towards_the_limit)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  for (gint i = 0; i < 3 * FILTERX_METRICS_LABELS_MAX; i++)
    {
      gchar value[16];
      g_snprintf(value, sizeof(value), "%d", i);
      _set_label(labels, "k", value);
      _set_label(labels, "e", i % 2 ? "y" : "x");
    }

  FilterXObject *args[] = { labels };
  filterx_object_unref(filterx_simple_function_dedup_metrics_labels(NULL, args, 1));
  _assert_labels(labels, (const gchar *[][2])
  {
    { "e", "y" }, { "k", "191" }
  }, 2);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_removed_labels_release_their_objects)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();
  FilterXObject *key = filterx_string_new("app", -1);
  FilterXObject *value = filterx_string_new("a", -1);

  _set_label(labels, "zone", "z");
  for (gint i = 0; i < 4 * FILTERX_METRICS_LABELS_MAX; i++)
    {
      FilterXObject *v = filterx_object_ref(value);
      cr_assert(filterx_object_set_subscript(labels, key, &v));
      filterx_object_unref(v);

      FilterXObject *args[] = { labels };
      FilterXObject *result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
      filterx_object_unref(result);
    }
  filterx_object_unref(value);
  filterx_object_unref(key);

  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "a" },
    { "zone", "z" },
  }, 2);

  filterx_object_unref(labels);
}
