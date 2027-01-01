/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2023-2024 László Várady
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

#include "stats/stats.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster.h"
#include "stats/stats-cluster-single.h"
#include "stats/stats-cluster-logpipe.h"
#include "stats/stats-cluster-hist.h"
#include "stats/stats-prometheus.h"
#include "timeutils/unixtime.h"
#include "scratch-buffers.h"
#include "mainloop.h"
#include "apphook.h"
#include "libtest/fake-time.h"

#include <float.h>
#include <limits.h>

static void
setup(void)
{
  app_startup();
}

static void
teardown(void)
{
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(stats_prometheus, .init = setup, .fini = teardown);

static StatsCounterItem *
_track_counter_locked(StatsCluster *sc, gint type)
{
  StatsCounterItem *counter;
  stats_lock();
  {
    counter = stats_cluster_track_counter(sc, type);
  }
  stats_unlock();
  return counter;
}

static inline StatsCluster *
test_single_cluster(const gchar *name, StatsClusterLabel *labels, gsize labels_len)
{
  StatsClusterKey key;
  stats_cluster_single_key_set(&key, name, labels, labels_len);
  return stats_cluster_new(&key);
}

static inline StatsCluster *
test_logpipe_cluster(const gchar *name, StatsClusterLabel *labels, gsize labels_len)
{
  StatsClusterKey key;
  stats_cluster_logpipe_key_set(&key, name, labels, labels_len);
  return stats_cluster_new(&key);
}

static inline void
assert_prometheus_format(StatsCluster *cluster, gint type,  const gchar *expected_prom_record)
{
  cr_assert(eq(str, stats_prometheus_format_counter(cluster, type, stats_cluster_get_counter(cluster, type))->str,
               expected_prom_record));
}

Test(stats_prometheus, test_prometheus_format_single)
{
  StatsCluster *cluster = test_single_cluster("test_name", NULL, 0);
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE, "syslogng_test_name 0\n");
  stats_cluster_free(cluster);

  StatsClusterLabel labels[] = { stats_cluster_label("app", "cisco") };
  cluster = test_single_cluster("test_name", labels, G_N_ELEMENTS(labels));
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE, "syslogng_test_name{app=\"cisco\"} 0\n");
  stats_cluster_free(cluster);

  StatsClusterLabel labels2[] =
  {
    stats_cluster_label("app", "cisco"),
    stats_cluster_label("sourceip", "127.0.0.1"),
    stats_cluster_label("customlabel", "value"),
  };
  cluster = test_single_cluster("test_name", labels2, G_N_ELEMENTS(labels2));
  stats_counter_inc(_track_counter_locked(cluster, SC_TYPE_SINGLE_VALUE));
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE,
                           "syslogng_test_name{app=\"cisco\",sourceip=\"127.0.0.1\",customlabel=\"value\"} 1\n");
  stats_cluster_free(cluster);
}

Test(stats_prometheus, test_prometheus_format_logpipe)
{
  StatsCluster *cluster = test_logpipe_cluster("test_name", NULL, 0);
  assert_prometheus_format(cluster, SC_TYPE_PROCESSED, "syslogng_test_name{result=\"processed\"} 0\n");
  stats_cluster_free(cluster);

  StatsClusterLabel labels[] = { stats_cluster_label("app", "cisco") };
  cluster = test_logpipe_cluster("test_name", labels, G_N_ELEMENTS(labels));
  assert_prometheus_format(cluster, SC_TYPE_DROPPED, "syslogng_test_name{app=\"cisco\",result=\"dropped\"} 0\n");
  stats_cluster_free(cluster);

  StatsClusterLabel labels2[] =
  {
    stats_cluster_label("app", "cisco"),
    stats_cluster_label("sourceip", "127.0.0.1"),
    stats_cluster_label("customlabel", "value"),
  };
  cluster = test_logpipe_cluster("test_name", labels2, G_N_ELEMENTS(labels2));
  stats_counter_inc(_track_counter_locked(cluster, SC_TYPE_WRITTEN));
  assert_prometheus_format(cluster, SC_TYPE_WRITTEN,
                           "syslogng_test_name{app=\"cisco\",sourceip=\"127.0.0.1\",customlabel=\"value\","
                           "result=\"delivered\"} 1\n");
  stats_cluster_free(cluster);
}

Test(stats_prometheus, test_prometheus_format_hist_buckets_are_cumulative)
{
  gchar *names[] = { "sum", "count", "max", "1", "2", "4", "+Inf", NULL };
  StatsClusterKey key;
  stats_cluster_hist_key_set(&key, "test_hist", NULL, 0);
  key.counter_group_init.counter.names = names;
  StatsCluster *cluster = stats_cluster_new(&key);

  /* observations: 1, 3, 3, 100 */
  stats_counter_add(_track_counter_locked(cluster, SC_TYPE_HIST_SUM), 107);
  stats_counter_add(_track_counter_locked(cluster, SC_TYPE_HIST_COUNT), 4);
  stats_counter_add(_track_counter_locked(cluster, SC_TYPE_HIST_BUCKET0), 1);
  _track_counter_locked(cluster, SC_TYPE_HIST_BUCKET1);
  stats_counter_add(_track_counter_locked(cluster, SC_TYPE_HIST_BUCKET2), 2);
  stats_counter_add(_track_counter_locked(cluster, SC_TYPE_HIST_BUCKET3), 1);

  assert_prometheus_format(cluster, SC_TYPE_HIST_SUM, "syslogng_test_hist_sum 107\n");
  assert_prometheus_format(cluster, SC_TYPE_HIST_COUNT, "syslogng_test_hist_count 4\n");
  assert_prometheus_format(cluster, SC_TYPE_HIST_BUCKET0, "syslogng_test_hist_bucket{le=\"1\"} 1\n");
  assert_prometheus_format(cluster, SC_TYPE_HIST_BUCKET1, "syslogng_test_hist_bucket{le=\"2\"} 1\n");
  assert_prometheus_format(cluster, SC_TYPE_HIST_BUCKET2, "syslogng_test_hist_bucket{le=\"4\"} 3\n");
  assert_prometheus_format(cluster, SC_TYPE_HIST_BUCKET3, "syslogng_test_hist_bucket{le=\"+Inf\"} 4\n");
  stats_cluster_free(cluster);
}

Test(stats_prometheus, test_prometheus_format_empty_label_value)
{
  StatsClusterLabel labels[] =
  {
    stats_cluster_label("app", ""),
    stats_cluster_label("sourceip", NULL),
    stats_cluster_label("customlabel", "value"),
  };
  StatsCluster *cluster = test_single_cluster("test_name", labels, G_N_ELEMENTS(labels));
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE, "syslogng_test_name{customlabel=\"value\"} 0\n");
  stats_cluster_free(cluster);

  StatsClusterLabel labels2[] =
  {
    stats_cluster_label("app", NULL),
    stats_cluster_label("sourceip", ""),
  };
  cluster = test_single_cluster("test_name", labels2, G_N_ELEMENTS(labels2));
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE, "syslogng_test_name 0\n");
  stats_cluster_free(cluster);

  cluster = test_logpipe_cluster("test_name", labels2, G_N_ELEMENTS(labels2));
  assert_prometheus_format(cluster, SC_TYPE_PROCESSED, "syslogng_test_name{result=\"processed\"} 0\n");
  stats_cluster_free(cluster);
}

Test(stats_prometheus, test_prometheus_format_sanitize)
{
  StatsClusterLabel labels[] =
  {
    stats_cluster_label("app.name:", "a"),
    stats_cluster_label("//source-ip\n", "\"b\""),
    stats_cluster_label("laűúőbel", "c\n"),
  };
  StatsCluster *cluster = test_single_cluster("test.name-http://localhost/ű#", labels, G_N_ELEMENTS(labels));
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE,
                           "syslogng_test_name_httplocalhost{app_name=\"a\",source_ip=\"\\\"b\\\"\",label=\"c\\n\"} 0\n");
  stats_cluster_free(cluster);
}

Test(stats_prometheus, test_prometheus_format_label_escaping)
{
  /* Exposition format:
   *
   * A label value can be any sequence of UTF-8 characters, but the
   * backslash (\), double-quote ("), and line feed (\n) characters have to be
   * escaped as \\, \", and \n, respectively.
   */

  StatsClusterLabel labels[] =
  {
    stats_cluster_label("control_chars", "a\a\tb\nc"),
    stats_cluster_label("backslashes", "a\\a\\t\\nb"),
    stats_cluster_label("quotes", "\"\"hello\""),
    stats_cluster_label("invalid_utf8", "a\xfa"),
    stats_cluster_label("utf8", "ű\"ő"),
    stats_cluster_label_len("nul", 3, "\0" "a\0" "b", 4),
  };
  StatsCluster *cluster = test_single_cluster("test_name", labels, G_N_ELEMENTS(labels));

  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE,
                           "syslogng_test_name{control_chars=\"a\a\tb\\nc\","
                           "backslashes=\"a\\\\a\\\\t\\\\nb\","
                           "quotes=\"\\\"\\\"hello\\\"\","
                           "invalid_utf8=\"a\\\\xfa\","
                           "utf8=\"ű\\\"ő\","
                           "nul=\"\\\\x00a\\\\x00b\"} 0\n");

  stats_cluster_free(cluster);
}

Test(stats_prometheus, test_prometheus_format_value)
{
  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_NONE, 9), "9"));

  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_GIB, 9), "9663676416"));
  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_MIB, 9), "9437184"));
  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_KIB, 9), "9216"));
  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_BYTES, 9), "9"));

  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_HOURS, 9), "32400"));
  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_MINUTES, 9), "540"));
  cr_assert(eq(str, stats_format_prometheus_format_value(SCU_SECONDS, 9), "9"));

  gdouble actual = g_ascii_strtod(stats_format_prometheus_format_value(SCU_MILLISECONDS, 9), NULL);
  cr_assert(epsilon_eq(dbl, actual, 0.009, DBL_EPSILON));

  actual = g_ascii_strtod(stats_format_prometheus_format_value(SCU_NANOSECONDS, 9), NULL);
  cr_assert(epsilon_eq(dbl, actual, 9e-9, DBL_EPSILON));
}


Test(stats_prometheus, test_prometheus_format_legacy)
{
  StatsClusterKey key;
  stats_cluster_single_key_legacy_set_with_name(&key, SCS_GLOBAL, "id", NULL, "value");
  StatsCluster *cluster = stats_cluster_new(&key);
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE, "syslogng_global_id 0\n");
  stats_cluster_free(cluster);

  stats_cluster_single_key_legacy_set_with_name(&key, SCS_GLOBAL, "id", NULL, "custom");
  cluster = stats_cluster_new(&key);
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE, "syslogng_global_id_custom 0\n");
  stats_cluster_free(cluster);

  stats_cluster_single_key_legacy_set_with_name(&key, SCS_SOURCE | SCS_TAG, "", "instance", "custom");
  cluster = stats_cluster_new(&key);
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE,
                           "syslogng_src_tag_custom{stat_instance=\"instance\"} 0\n");
  stats_cluster_free(cluster);

  stats_cluster_single_key_legacy_set_with_name(&key, SCS_SOURCE | SCS_TAG, "id", "instance", "custom");
  cluster = stats_cluster_new(&key);
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE,
                           "syslogng_src_tag_custom{id=\"id\",stat_instance=\"instance\"} 0\n");
  stats_cluster_free(cluster);

  stats_cluster_logpipe_key_legacy_set(&key, SCS_SOURCE | SCS_TAG, "id", "instance");
  cluster = stats_cluster_new(&key);
  assert_prometheus_format(cluster, SC_TYPE_PROCESSED,
                           "syslogng_src_tag_processed{id=\"id\",stat_instance=\"instance\"} 0\n");
  stats_cluster_free(cluster);
}

Test(stats_prometheus, test_prometheus_format_legacy_alias_is_ignored)
{
  StatsClusterKey key;
  stats_cluster_single_key_set(&key, "name", NULL, 0);
  stats_cluster_single_key_add_legacy_alias_with_name(&key, SCS_SOURCE | SCS_TAG, "", "instance", "custom");
  StatsCluster *cluster = stats_cluster_new(&key);
  assert_prometheus_format(cluster, SC_TYPE_SINGLE_VALUE, "syslogng_name 0\n");
  stats_cluster_free(cluster);
}
