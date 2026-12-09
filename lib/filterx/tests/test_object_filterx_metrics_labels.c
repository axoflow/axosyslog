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

/* the labels are sorted, and the blob is what they serialize to */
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

  GString *serialized = g_string_new(NULL);
  stats_cluster_labels_serialize(l, len, serialized);
  StatsClusterLabelsBlob blob;
  filterx_object_metrics_labels_get_blob(labels, &blob);
  cr_assert(eq(sz, blob.len, serialized->len));
  cr_assert(eq(int, memcmp(blob.data, serialized->str, blob.len), 0));
  cr_assert(eq(uint, blob.hash, stats_cluster_labels_blob_hash(serialized->str, serialized->len)));
  g_string_free(serialized, TRUE);
}

Test(filterx_object_metrics_labels, test_blob_follows_the_labels_and_dedup_sorts_them_again)
{
  FilterXObject *labels = filterx_object_metrics_labels_new(4);

  _set_label(labels, "zone", "a");
  _set_label(labels, "app", "b");
  _set_label(labels, "zone", "c");
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "b" }, { "zone", "a" }, { "zone", "c" }
  }, 3);

  _set_label(labels, "host", "d");
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "b" }, { "host", "d" }, { "zone", "a" }, { "zone", "c" }
  }, 4);

  /* the last value of a name wins; dedup goes through a hash table, the
   * labels have to come back sorted */
  FilterXObject *args[] = { labels };
  FilterXObject *result = filterx_simple_function_dedup_metrics_labels(NULL, args, 1);
  cr_assert(filterx_boolean_get_value(result));
  filterx_object_unref(result);
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "b" }, { "host", "d" }, { "zone", "c" }
  }, 3);

  FilterXObject *key = filterx_string_new("host", -1);
  cr_assert(filterx_object_unset_key(labels, key));
  filterx_object_unref(key);
  _assert_labels(labels, (const gchar *[][2])
  {
    { "app", "b" }, { "zone", "c" }
  }, 2);

  filterx_object_unref(labels);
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
