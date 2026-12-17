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
#include "filterx/object-null.h"
#include "filterx/object-dict.h"
#include "filterx/object-extractor.h"
#include "filterx/filterx-config.h"
#include "stats/stats-cluster.h"

#include "apphook.h"
#include "scratch-buffers.h"
#include "cfg.h"

static void
_set_label(FilterXObject *labels, const gchar *name, const gchar *value)
{
  FilterXObject *key = filterx_string_new(name, -1);
  FilterXObject *v = filterx_string_new(value, -1);
  cr_assert(filterx_object_set_subscript(labels, key, &v));
  filterx_object_unref(v);
  filterx_object_unref(key);
}

#define _assert_repr(labels, expected) _assert_formatted_at(__LINE__, labels, expected, filterx_object_repr)
#define _assert_str(labels, expected) _assert_formatted_at(__LINE__, labels, expected, filterx_object_str)
static void
_assert_formatted_at(gint line, FilterXObject *labels, const gchar *expected,
                     gboolean (*format)(FilterXObject *, GString *))
{
  GString *buf = g_string_new(NULL);
  cr_assert(format(labels, buf), "line %d", line);
  cr_assert(eq(str, buf->str, (gchar *) expected), "line %d", line);
  g_string_free(buf, TRUE);
}

/* the blob is what the labels pack into */
static void
_assert_blob_follows_the_labels(FilterXObject *labels)
{
  gsize len;
  StatsClusterLabel *l = filterx_object_metrics_labels_get_value_ref(labels, &len);

  GString *packed = g_string_new(NULL);
  stats_cluster_labels_pack(l, len, packed);
  StatsClusterLabelsBlob blob;
  filterx_object_metrics_labels_get_blob(labels, &blob);
  cr_assert(eq(sz, blob.len, packed->len));
  cr_assert(eq(int, memcmp(blob.data, packed->str, blob.len), 0));
  cr_assert(eq(uint, blob.hash, stats_cluster_labels_blob_hash(packed->str, packed->len)));
  g_string_free(packed, TRUE);
}

/* the labels are sorted and deduped, and the blob is what they pack into */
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
  _assert_blob_follows_the_labels(labels);
}

Test(filterx_object_metrics_labels, test_blob_follows_the_labels)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "zone", "a");
  _set_label(labels, "app", "b");
  _set_label(labels, "zone", "c");
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "b" }, { "zone", "c" }
  }, 2);

  _set_label(labels, "host", "d");
  _set_label(labels, "zone", "e");
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "b" }, { "host", "d" }, { "zone", "e" }
  }, 3);

  FilterXObject *key = filterx_string_new("host", -1);
  cr_assert(filterx_object_unset_key(labels, key));
  filterx_object_unref(key);
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "b" }, { "zone", "e" }
  }, 2);

  filterx_object_unref(labels);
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
  configuration = cfg_new_snippet();
}

static void
teardown(void)
{
  cfg_free(configuration);
  deinit_libtest_filterx();
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(filterx_object_metrics_labels, .init = setup, .fini = teardown);

Test(filterx_object_metrics_labels, test_dedup_keeps_the_last_value_of_each_name)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "b", "1");
  _set_label(labels, "a", "2");
  _set_label(labels, "b", "3");
  _set_label(labels, "a", "4");
  _set_label(labels, "c", "5");
  _set_label(labels, "b", "6");
  _assert_repr(labels, "metrics_labels('{b=\"1\",a=\"2\",b=\"3\",a=\"4\",c=\"5\",b=\"6\"}')");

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
    {
      _set_label(labels, "l0", i % 2 ? "b" : "c");
      _assert_blob_follows_the_labels(labels);
    }

  cr_assert(filterx_object_len(labels, &len));
  cr_assert(eq(u64, len, FILTERX_METRICS_LABELS_MAX));
  key = filterx_string_new("l0", -1);
  value = filterx_object_get_subscript(labels, key);
  _assert_string_value(value, "b");
  filterx_object_unref(value);
  filterx_object_unref(key);

  /* so does an empty value, which drops it */
  _set_label(labels, "l1", "");
  cr_assert(filterx_object_len(labels, &len));
  cr_assert(eq(u64, len, FILTERX_METRICS_LABELS_MAX - 1));
  key = filterx_string_new("l1", -1);
  cr_assert_not(filterx_object_is_key_set(labels, key));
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
      _set_label(labels, "e", i % 2 ? "" : "x");
    }

  /* the last value of "e" is empty, which drops it */
  _assert_labels(labels, (const gchar *[][2])
  {
    { "k", "191" },
  }, 1);

  filterx_object_unref(labels);
}

static void
_set_null_label(FilterXObject *labels, const gchar *name)
{
  FilterXObject *key = filterx_string_new(name, -1);
  FilterXObject *v = filterx_null_new();
  cr_assert(filterx_object_set_subscript(labels, key, &v));
  filterx_object_unref(v);
  filterx_object_unref(key);
}

Test(filterx_object_metrics_labels, test_empty_value_drops_the_name_in_dedup)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "app", "a");
  _set_label(labels, "app", "");
  _set_label(labels, "host", "h");
  _set_null_label(labels, "host");
  _set_label(labels, "zone", "");
  _set_label(labels, "zone", "z");
  _set_null_label(labels, "vendor");

  /* the last value of each name decides, an empty one drops the name */
  guint64 len;
  cr_assert(filterx_object_len(labels, &len));
  cr_assert(eq(u64, len, 1));

  FilterXObject *key = filterx_string_new("host", -1);
  cr_assert_not(filterx_object_is_key_set(labels, key));
  cr_assert_null(filterx_object_get_subscript(labels, key));
  filterx_object_unref(key);

  FilterXObject *args[] = { labels };
  FilterXObject *result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  cr_assert(filterx_boolean_get_value(result));
  filterx_object_unref(result);
  _assert_labels(labels, (const gchar *[][2])
  {
    { "zone", "z" },
  }, 1);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_labels_used_by_a_metric_are_deduped)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "app", "a");
  _set_label(labels, "app", "");
  _set_null_label(labels, "host");
  _set_label(labels, "zone", "z");
  _set_label(labels, "zone", "y");

  /* without a dedup_metrics_labels() call */
  _assert_labels(labels, (const gchar *[][2])
  {
    { "zone", "y" },
  }, 1);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_reading_the_labels_dedups_them_only_repr_shows_them_as_set)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "b", "1");
  _set_label(labels, "a", "2");
  _set_label(labels, "b", "3");
  _assert_repr(labels, "metrics_labels('{b=\"1\",a=\"2\",b=\"3\"}')");

  _assert_str(labels, "metrics_labels('{a=\"2\",b=\"3\"}')");
  _assert_repr(labels, "metrics_labels('{a=\"2\",b=\"3\"}')");

  _set_label(labels, "a", "4");
  FilterXObject *key = filterx_string_new("a", -1);
  FilterXObject *value = filterx_object_get_subscript(labels, key);
  cr_assert(filterx_object_is_type(value, &FILTERX_TYPE_NAME(string)));
  _assert_string_value(value, "4");
  filterx_object_unref(value);
  filterx_object_unref(key);
  _assert_repr(labels, "metrics_labels('{a=\"4\",b=\"3\"}')");

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_clone_keeps_empty_values)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "app", "a");
  _set_label(labels, "app", "");
  _set_label(labels, "zone", "z");

  FilterXObject *cloned = filterx_object_dup(labels);
  FilterXObject *args[] = { cloned };
  FilterXObject *result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  cr_assert(filterx_boolean_get_value(result));
  filterx_object_unref(result);
  _assert_labels(cloned, (const gchar *[][2])
  {
    { "zone", "z" },
  }, 1);

  filterx_object_unref(cloned);
  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_clone_is_independent_of_the_original)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "zone", "z");
  _set_label(labels, "app", "a");
  FilterXObject *args[] = { labels };
  FilterXObject *result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  filterx_object_unref(result);

  FilterXObject *cloned = filterx_object_dup(labels);
  _set_label(cloned, "host", "h");
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "a" },
    { "zone", "z" },
  }, 2);
  filterx_object_unref(labels);

  args[0] = cloned;
  result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  filterx_object_unref(result);
  _assert_labels(cloned, (const gchar *[][2])
  {
    { "app", "a" },
    { "host", "h" },
    { "zone", "z" },
  }, 3);

  filterx_object_unref(cloned);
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

static void
_set_dict_elem(FilterXObject *dict, const gchar *name, FilterXObject *value)
{
  FilterXObject *key = filterx_string_new(name, -1);
  cr_assert(filterx_object_set_subscript(dict, key, &value));
  filterx_object_unref(value);
  filterx_object_unref(key);
}

Test(filterx_object_metrics_labels, test_add_inplace_appends_the_elements_of_a_dict)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();
  _set_label(labels, "app", "a");
  _set_label(labels, "zone", "z");

  FilterXObject *dict = filterx_dict_new();
  _set_dict_elem(dict, "port", filterx_integer_new(514));
  _set_dict_elem(dict, "zone", filterx_string_new("", -1));
  _set_dict_elem(dict, "nothing", filterx_null_new());
  _set_dict_elem(dict, "host", filterx_string_new("h", -1));

  FilterXObject *result = filterx_object_add_inplace(labels, dict);
  cr_assert(result == labels);
  filterx_object_unref(result);
  filterx_object_unref(dict);

  FilterXObject *args[] = { labels };
  result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  filterx_object_unref(result);
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "a" },
    { "host", "h" },
    { "port", "514" },
  }, 3);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_add_inplace_of_itself_changes_nothing)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();
  const gchar *expected[FILTERX_METRICS_LABELS_MAX][2];
  gchar names[FILTERX_METRICS_LABELS_MAX][16];

  /* every slot is taken */
  for (gint i = 0; i < FILTERX_METRICS_LABELS_MAX; i++)
    {
      g_snprintf(names[i], sizeof(names[i]), "name%02d", i);
      _set_label(labels, names[i], "value");
      expected[i][0] = names[i];
      expected[i][1] = "value";
    }

  FilterXObject *result = filterx_object_add_inplace(labels, labels);
  cr_assert(result == labels);
  filterx_object_unref(result);
  _assert_labels(labels, expected, FILTERX_METRICS_LABELS_MAX);

  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_add_inplace_refuses_a_non_mapping)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();
  FilterXObject *other = filterx_string_new("x", -1);

  cr_assert_null(filterx_object_add_inplace(labels, other));
  filterx_eval_clear_errors();

  filterx_object_unref(other);
  filterx_object_unref(labels);
}

Test(filterx_object_metrics_labels, test_freeze_dedups_and_packs)
{
  FilterXObject *labels = filterx_object_metrics_labels_new();

  _set_label(labels, "b", "1");
  _set_label(labels, "a", "2");
  _set_label(labels, "b", "3");
  _set_label(labels, "c", "");

  filterx_config_freeze_object(configuration, &labels);
  cr_assert(filterx_object_is_preserved(labels));

  /* reads of a frozen object must not change it: this asserts if they did */
  _assert_repr(labels, "metrics_labels('{a=\"2\",b=\"3\"}')");
  _assert_labels(labels, (const gchar *[][2])
  {
    { "a", "2" }, { "b", "3" }
  }, 2);
}
