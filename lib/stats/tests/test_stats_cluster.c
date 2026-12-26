/*
 * Copyright (c) 2013 Balabit
 * Copyright (c) 2013 Balázs Scheidler <bazsi@balabit.hu>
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

#include "stats/stats-registry.h"
#include "stats/stats-cluster.h"
#include "stats/stats-cluster-single.h"
#include "stats/stats-cluster-hist.h"
#include "stats/stats-cluster-logpipe.h"
#include "apphook.h"

#include <string.h>

guint SCS_FILE;

static void
setup(void)
{
  app_startup();
  SCS_FILE = stats_register_type("file");
}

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

static void
_untrack_counter_locked(StatsCluster *sc, gint type, StatsCounterItem **counter)
{
  stats_lock();
  {
    stats_cluster_untrack_counter(sc, type, counter);
  }
  stats_unlock();
}

Test(stats_cluster, test_stats_cluster_single)
{
  StatsCluster *sc;
  StatsClusterKey sc_key;
  stats_cluster_single_key_legacy_set(&sc_key, SCS_GLOBAL, "logmsg_allocated_bytes", NULL);

  sc = stats_cluster_new(&sc_key);
  cr_assert(eq(str, sc->query_key, "global.logmsg_allocated_bytes"), "Unexpected query key");
  cr_assert(eq(u16, sc->counter_group.capacity, 1), "Invalid group capacity");
  stats_cluster_free(sc);
}

Test(stats_cluster, test_stats_cluster_single_with_name_with_heap_allocated_string)
{
  const gchar *string_literal_name = "test_name";
  StatsCluster *sc;
  StatsClusterKey sc_key;

  GString *heap_allocated_name = g_string_new(string_literal_name);
  stats_cluster_single_key_legacy_set_with_name(&sc_key, SCS_GLOBAL, "id", "instance", heap_allocated_name->str);

  sc = stats_cluster_new(&sc_key);

  g_string_truncate(heap_allocated_name, 0);
  g_string_free(heap_allocated_name, TRUE);
  cr_assert(eq(str, sc->counter_group.counter_names[0], string_literal_name),
            "Unexpected counter name: %s", sc->counter_group.counter_names[0]);

  stats_cluster_free(sc);
}

Test(stats_cluster, test_stats_cluster_new_replaces_NULL_with_an_empty_string)
{
  StatsCluster *sc;
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, NULL, NULL );

  sc = stats_cluster_new(&sc_key);
  cr_assert(eq(str, sc->key.legacy.id, ""), "StatsCluster->id is not properly defaulted to an empty string");
  cr_assert(eq(str, sc->key.legacy.instance, ""),
            "StatsCluster->instance is not properly defaulted to an empty string");
  stats_cluster_free(sc);
}

static void
assert_stats_cluster_equals(StatsCluster *sc1, StatsCluster *sc2)
{
  cr_assert(stats_cluster_key_equal(&sc1->key, &sc2->key), "unexpected unequal StatsClusters");
}

static void
assert_stats_cluster_mismatches(StatsCluster *sc1, StatsCluster *sc2)
{
  cr_assert(not(stats_cluster_key_equal(&sc1->key, &sc2->key)), "unexpected equal StatsClusters");
}

static void
assert_stats_cluster_equals_and_free(StatsCluster *sc1, StatsCluster *sc2)
{
  assert_stats_cluster_equals(sc1, sc2);
  stats_cluster_free(sc1);
  stats_cluster_free(sc2);
}

static void
assert_stats_cluster_mismatches_and_free(StatsCluster *sc1, StatsCluster *sc2)
{
  assert_stats_cluster_mismatches(sc1, sc2);
  stats_cluster_free(sc1);
  stats_cluster_free(sc2);
}

Test(stats_cluster, test_stats_cluster_equal_if_component_id_and_instance_are_the_same)
{
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance" );
  assert_stats_cluster_equals_and_free(stats_cluster_new(&sc_key),
                                       stats_cluster_new(&sc_key));

  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance1" );
  StatsClusterKey sc_key2;
  stats_cluster_logpipe_key_legacy_set(&sc_key2, SCS_SOURCE | SCS_FILE, "id", "instance2" );
  assert_stats_cluster_mismatches_and_free(stats_cluster_new(&sc_key),
                                           stats_cluster_new(&sc_key2));

  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id1", "instance" );
  stats_cluster_logpipe_key_legacy_set(&sc_key2, SCS_SOURCE | SCS_FILE, "id2", "instance" );
  assert_stats_cluster_mismatches_and_free(stats_cluster_new(&sc_key),
                                           stats_cluster_new(&sc_key2));

  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance" );
  stats_cluster_logpipe_key_legacy_set(&sc_key2, SCS_DESTINATION | SCS_FILE, "id", "instance" );
  assert_stats_cluster_mismatches_and_free(stats_cluster_new(&sc_key),
                                           stats_cluster_new(&sc_key2));
}

Test(stats_cluster, test_stats_cluster_key_not_equal_when_custom_tags_are_different)
{
  StatsClusterKey sc_key1;
  StatsClusterKey sc_key2;
  stats_cluster_single_key_legacy_set_with_name(&sc_key1, SCS_SOURCE | SCS_FILE, "id", "instance", "name1");
  stats_cluster_single_key_legacy_set_with_name(&sc_key2, SCS_SOURCE | SCS_FILE, "id", "instance", "name2");
  StatsCluster *sc1 = stats_cluster_new(&sc_key1);
  StatsCluster *sc2 = stats_cluster_new(&sc_key2);

  cr_assert(not(stats_cluster_key_equal(&sc_key1, &sc_key2)), "%s", __FUNCTION__);

  stats_cluster_free(sc1);
  stats_cluster_free(sc2);
}

Test(stats_cluster, test_stats_cluster_key_equal_when_custom_tags_are_the_same)
{
  StatsClusterKey sc_key1;
  StatsClusterKey sc_key2;
  stats_cluster_single_key_legacy_set_with_name(&sc_key1, SCS_SOURCE | SCS_FILE, "id", "instance", "name");
  stats_cluster_single_key_legacy_set_with_name(&sc_key2, SCS_SOURCE | SCS_FILE, "id", "instance", "name");
  StatsCluster *sc1 = stats_cluster_new(&sc_key1);
  StatsCluster *sc2 = stats_cluster_new(&sc_key2);

  cr_assert(stats_cluster_key_equal(&sc_key1, &sc_key2), "%s", __FUNCTION__);


  stats_cluster_free(sc1);
  stats_cluster_free(sc2);
}

static inline void
assert_key_equal(StatsClusterKey k1, StatsClusterKey k2, gboolean equal)
{
  StatsClusterKey key1, key2;
  stats_cluster_logpipe_key_set(&key1, k1.name, k1.labels, k1.labels_len);
  stats_cluster_logpipe_key_set(&key2, k2.name, k2.labels, k2.labels_len);
  cr_assert(eq(int, stats_cluster_key_equal(&key1, &key2), equal));
  cr_assert(eq(int, stats_cluster_key_hash(&key1) == stats_cluster_key_hash(&key2), equal));
}

static inline StatsClusterKey
test_cluster_key(const gchar *name, StatsClusterLabel *labels, gsize labels_len)
{
  return (StatsClusterKey)
  {
    .name = name,
    .labels = labels,
    .labels_len = labels_len
  };
}

Test(stats_cluster, test_stats_cluster_key)
{
  StatsClusterLabel labels1[] =
  {
    stats_cluster_label("app", "cisco"),
    stats_cluster_label("sourceip", "127.0.0.1"),
    stats_cluster_label("customlabel", "value"),
  };
  StatsClusterLabel labels2[] = { stats_cluster_label("app", "cisco") };

  assert_key_equal(test_cluster_key("name", NULL, 0), test_cluster_key("name", NULL, 0), TRUE);
  assert_key_equal(test_cluster_key("name", labels1, G_N_ELEMENTS(labels1)),
                   test_cluster_key("name", labels1, G_N_ELEMENTS(labels1)), TRUE);
  assert_key_equal(test_cluster_key("name", labels2, G_N_ELEMENTS(labels2)),
                   test_cluster_key("name", labels2, G_N_ELEMENTS(labels2)), TRUE);
  assert_key_equal(test_cluster_key("name", labels1, G_N_ELEMENTS(labels1)),
                   test_cluster_key("name", NULL, 0), FALSE);
  assert_key_equal(test_cluster_key("name", labels1, G_N_ELEMENTS(labels1)),
                   test_cluster_key("name", labels2, G_N_ELEMENTS(labels2)), FALSE);

  assert_key_equal(test_cluster_key("name", NULL, 0), test_cluster_key("name2", NULL, 0), FALSE);
  assert_key_equal(test_cluster_key("name", labels1, G_N_ELEMENTS(labels1)),
                   test_cluster_key("name2", labels1, G_N_ELEMENTS(labels1)), FALSE);
  assert_key_equal(test_cluster_key("name", labels1, G_N_ELEMENTS(labels1)),
                   test_cluster_key("name2", NULL, 0), FALSE);
  assert_key_equal(test_cluster_key("name", labels1, G_N_ELEMENTS(labels1)),
                   test_cluster_key("name2", labels2, G_N_ELEMENTS(labels2)), FALSE);
}

/* @key with its labels packed into @blob_buffer */
static void
_set_key_with_blob(StatsClusterKey *key, const gchar *name, StatsClusterLabel *labels, gsize labels_len,
                   GString *blob_buffer)
{
  stats_cluster_logpipe_key_set(key, name, labels, labels_len);

  g_string_truncate(blob_buffer, 0);
  stats_cluster_labels_pack(labels, labels_len, blob_buffer);
  StatsClusterLabelsBlob blob;
  stats_cluster_labels_blob_init(&blob, blob_buffer->str, blob_buffer->len);
  stats_cluster_key_set_labels_blob(key, &blob);
}

static void
_assert_labels_match_with_and_without_blob(StatsClusterLabel *l1, gsize l1_len, StatsClusterLabel *l2, gsize l2_len,
                                           gboolean equal)
{
  GString *b1 = g_string_new(NULL);
  GString *b2 = g_string_new(NULL);
  StatsClusterKey plain1, plain2, blob1, blob2, cloned1;

  stats_cluster_logpipe_key_set(&plain1, "name", l1, l1_len);
  stats_cluster_logpipe_key_set(&plain2, "name", l2, l2_len);
  _set_key_with_blob(&blob1, "name", l1, l1_len, b1);
  _set_key_with_blob(&blob2, "name", l2, l2_len, b2);
  stats_cluster_key_clone(&cloned1, &plain1);

  const StatsClusterKey *firsts[] = { &plain1, &blob1, &cloned1 };
  const StatsClusterKey *seconds[] = { &plain2, &blob2 };
  for (gsize i = 0; i < G_N_ELEMENTS(firsts); i++)
    for (gsize j = 0; j < G_N_ELEMENTS(seconds); j++)
      {
        cr_assert(eq(int, stats_cluster_key_equal(firsts[i], seconds[j]), equal), "keys %zu and %zu", i, j);
        cr_assert(eq(int, stats_cluster_key_hash(firsts[i]) == stats_cluster_key_hash(seconds[j]), equal),
                  "hashes of keys %zu and %zu", i, j);
      }

  stats_cluster_key_cloned_free(&cloned1);
  g_string_free(b1, TRUE);
  g_string_free(b2, TRUE);
}

Test(stats_cluster, test_stats_cluster_key_labels_blob_agrees_with_the_labels)
{
  StatsClusterLabel labels1[] =
  {
    stats_cluster_label("app", "cisco"),
    stats_cluster_label("customlabel", "value"),
    stats_cluster_label("sourceip", "127.0.0.1"),
  };
  StatsClusterLabel labels2[] = { stats_cluster_label("app", "cisco") };
  StatsClusterLabel ab_c[] = { stats_cluster_label("ab", "c") };
  StatsClusterLabel a_bc[] = { stats_cluster_label("a", "bc") };
  StatsClusterLabel two_labels[] = { stats_cluster_label("a", "b"), stats_cluster_label("c", "d") };
  /* what the value of "a" and the second label look like packed */
  StatsClusterLabel one_label[] = { stats_cluster_label_len("a", 1, "b\1c\1d", 5) };
  StatsClusterLabel null_value[] = { stats_cluster_label("a", NULL) };
  StatsClusterLabel empty_value[] = { stats_cluster_label("a", "") };

  _assert_labels_match_with_and_without_blob(labels1, G_N_ELEMENTS(labels1), labels1, G_N_ELEMENTS(labels1), TRUE);
  _assert_labels_match_with_and_without_blob(NULL, 0, NULL, 0, TRUE);
  _assert_labels_match_with_and_without_blob(labels1, G_N_ELEMENTS(labels1), labels2, G_N_ELEMENTS(labels2), FALSE);
  _assert_labels_match_with_and_without_blob(labels2, G_N_ELEMENTS(labels2), NULL, 0, FALSE);

  /* the lengths keep the label boundaries */
  _assert_labels_match_with_and_without_blob(ab_c, G_N_ELEMENTS(ab_c), a_bc, G_N_ELEMENTS(a_bc), FALSE);
  _assert_labels_match_with_and_without_blob(two_labels, G_N_ELEMENTS(two_labels), one_label, G_N_ELEMENTS(one_label),
                                             FALSE);

  /* lengths of 255 and above are encoded differently from shorter ones, and
   * a block too large for the stack is hashed on the heap */
  gchar long_value[5000];
  memset(long_value, 'x', sizeof(long_value));
  const gsize long_lens[] = { 254, 255, 256, 300, 5000 };
  for (gsize i = 0; i < G_N_ELEMENTS(long_lens); i++)
    {
      StatsClusterLabel li[] = { stats_cluster_label_len("a", 1, long_value, long_lens[i]), stats_cluster_label("c", "d") };
      StatsClusterLabel li_copy[] = { stats_cluster_label_len("a", 1, long_value, long_lens[i]), stats_cluster_label("c", "d") };
      _assert_labels_match_with_and_without_blob(li, G_N_ELEMENTS(li), li_copy, G_N_ELEMENTS(li_copy), TRUE);

      for (gsize j = i + 1; j < G_N_ELEMENTS(long_lens); j++)
        {
          StatsClusterLabel lj[] = { stats_cluster_label_len("a", 1, long_value, long_lens[j]), stats_cluster_label("c", "d") };
          _assert_labels_match_with_and_without_blob(li, G_N_ELEMENTS(li), lj, G_N_ELEMENTS(lj), FALSE);
        }
    }

  /* as label by label: no value and an empty one are the same */
  _assert_labels_match_with_and_without_blob(null_value, G_N_ELEMENTS(null_value), empty_value,
                                             G_N_ELEMENTS(empty_value), TRUE);
}

Test(stats_cluster, test_stats_cluster_labels_pack_uses_one_byte_for_short_lengths)
{
  gchar long_value[255];
  memset(long_value, 'x', sizeof(long_value));
  StatsClusterLabel labels[] =
  {
    stats_cluster_label("app", "cisco"),
    stats_cluster_label("empty", NULL),
    stats_cluster_label_len("long", 4, long_value, sizeof(long_value)),
  };
  GString *blob = g_string_new("");

  stats_cluster_labels_pack(labels, 2, blob);
  cr_assert_eq(blob->len, (1 + 3) + (1 + 5) + (1 + 5) + 1);
  cr_assert(memcmp(blob->str, "\3app\5cisco\5empty\0", blob->len) == 0);

  g_string_truncate(blob, 0);
  stats_cluster_labels_pack(&labels[2], 1, blob);
  cr_assert_eq(blob->len, (1 + 4) + (1 + 4 + 255));
  cr_assert_eq((guchar) blob->str[5], 255);

  g_string_free(blob, TRUE);
}

Test(stats_cluster, test_stats_cluster_labels_sort_is_sorted_and_stable)
{
  StatsClusterLabel labels[] =
  {
    stats_cluster_label("vendor", "1"),
    stats_cluster_label("app", "2"),
    stats_cluster_label("host", "3"),
    stats_cluster_label("app", "4"),
    stats_cluster_label("zone", "5"),
    stats_cluster_label("app", "6"),
    stats_cluster_label("a", "7"),
  };
  const gchar *expected[][2] =
  {
    { "a", "7" }, { "app", "2" }, { "app", "4" }, { "app", "6" }, { "host", "3" }, { "vendor", "1" }, { "zone", "5" },
  };

  stats_cluster_labels_sort(labels, G_N_ELEMENTS(labels));

  for (gsize i = 0; i < G_N_ELEMENTS(labels); i++)
    {
      cr_assert(eq(str, (gchar *) labels[i].name, (gchar *) expected[i][0]), "name at %zu", i);
      cr_assert(eq(str, (gchar *) labels[i].value, (gchar *) expected[i][1]), "value at %zu", i);
    }

  stats_cluster_labels_sort(labels, 0);
}

Test(stats_cluster, test_stats_cluster_key_legacy_alias)
{
  StatsClusterKey key1, key2, key3;
  stats_cluster_logpipe_key_set(&key1, "name", NULL, 0);
  stats_cluster_logpipe_key_add_legacy_alias(&key1, SCS_FILE, "id", "instance");

  stats_cluster_logpipe_key_set(&key2, "name2", NULL, 0);
  stats_cluster_logpipe_key_add_legacy_alias(&key2, SCS_FILE, "id2", "instance");

  stats_cluster_logpipe_key_set(&key3, "name", NULL, 0);

  cr_assert(stats_cluster_key_equal(&key1, &key1));
  cr_assert(eq(uint, stats_cluster_key_hash(&key1), stats_cluster_key_hash(&key1)));

  cr_assert(not(stats_cluster_key_equal(&key1, &key2)));
  cr_assert(ne(uint, stats_cluster_key_hash(&key1), stats_cluster_key_hash(&key2)));

  cr_assert(not(stats_cluster_key_equal(&key1, &key3)));
  cr_assert(ne(uint, stats_cluster_key_hash(&key1), stats_cluster_key_hash(&key3)));
}

typedef struct _ValidateCountersState
{
  gint type1;
  va_list types;
  gint validate_count;
} ValidateCountersState;

static void
_validate_yielded_counters(StatsCluster *sc, gint type, StatsCounterItem *counter, gpointer user_data)
{
  ValidateCountersState *st = (ValidateCountersState *) user_data;
  gint t;

  t = va_arg(st->types, gint);
  cr_assert(ge(int, t, 0), "foreach counter returned a new counter, but we expected the end already");
  cr_assert(eq(int, type, t), "Counter type mismatch");
  st->validate_count++;
}

static void
assert_stats_foreach_yielded_counters_matches(StatsCluster *sc, ...)
{
  ValidateCountersState st;
  va_list va;
  gint type_count = 0;
  gint t;

  va_start(va, sc);
  st.validate_count = 0;
  va_copy(st.types, va);

  t = va_arg(va, gint);
  while (t >= 0)
    {
      type_count++;
      t = va_arg(va, gint);
    }

  stats_cluster_foreach_counter(sc, _validate_yielded_counters, &st);
  va_end(va);

  cr_assert(eq(int, type_count, st.validate_count), "the number of validated counters mismatch the expected size");
}

Test(stats_cluster, test_stats_foreach_counter_yields_tracked_counters)
{
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance" );
  StatsCluster *sc = stats_cluster_new(&sc_key);

  assert_stats_foreach_yielded_counters_matches(sc, -1);

  _track_counter_locked(sc, SC_TYPE_PROCESSED);
  assert_stats_foreach_yielded_counters_matches(sc, SC_TYPE_PROCESSED, -1);

  _track_counter_locked(sc, SC_TYPE_STAMP);
  assert_stats_foreach_yielded_counters_matches(sc, SC_TYPE_PROCESSED, SC_TYPE_STAMP, -1);
  stats_cluster_free(sc);
}

Test(stats_cluster, test_stats_foreach_counter_never_forgets_untracked_counters)
{
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance" );
  StatsCluster *sc = stats_cluster_new(&sc_key);
  StatsCounterItem *processed, *stamp;

  processed = _track_counter_locked(sc, SC_TYPE_PROCESSED);
  stamp = _track_counter_locked(sc, SC_TYPE_STAMP);

  _untrack_counter_locked(sc, SC_TYPE_PROCESSED, &processed);
  assert_stats_foreach_yielded_counters_matches(sc, SC_TYPE_PROCESSED, SC_TYPE_STAMP, -1);
  _untrack_counter_locked(sc, SC_TYPE_STAMP, &stamp);
  assert_stats_foreach_yielded_counters_matches(sc, SC_TYPE_PROCESSED, SC_TYPE_STAMP, -1);

  stats_cluster_free(sc);
}

static void
assert_stats_component_name(gint component, const gchar *expected)
{
  gchar buf[32];
  const gchar *name;
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, component, NULL, NULL );
  StatsCluster *sc = stats_cluster_new(&sc_key);

  name = stats_cluster_get_component_name(sc, buf, sizeof(buf));
  cr_assert(eq(str, name, expected), "component name mismatch");
  stats_cluster_free(sc);
}

Test(stats_cluster, test_get_component_name_translates_component_to_name_properly)
{
  assert_stats_component_name(SCS_SOURCE | SCS_FILE, "src.file");
  assert_stats_component_name(SCS_DESTINATION | SCS_FILE, "dst.file");
  assert_stats_component_name(SCS_GLOBAL, "global");
  assert_stats_component_name(SCS_SOURCE | SCS_GROUP, "source");
  assert_stats_component_name(SCS_DESTINATION | SCS_GROUP, "destination");
}

Test(stats_cluster, test_get_counter)
{
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance" );
  StatsCluster *sc = stats_cluster_new(&sc_key);
  StatsCounterItem *processed;

  cr_assert(zero(ptr, stats_cluster_get_counter(sc, SC_TYPE_PROCESSED)), "get counter before tracked");
  processed = _track_counter_locked(sc, SC_TYPE_PROCESSED);
  cr_assert(eq(ptr, stats_cluster_get_counter(sc, SC_TYPE_PROCESSED), processed), "get counter after tracked");

  StatsCounterItem *saved_processed = processed;
  _untrack_counter_locked(sc, SC_TYPE_PROCESSED, &processed);
  cr_assert(zero(ptr, processed), "untrack counter");
  cr_assert(eq(ptr, stats_cluster_get_counter(sc, SC_TYPE_PROCESSED), saved_processed),
            "get counter after untracked");
  stats_cluster_free(sc);
}

Test(stats_cluster, test_register_type)
{
  guint first = stats_register_type("HAL");
  guint second = stats_register_type("Just what do you think you are doing, Dave?");
  cr_assert(eq(uint, first + 1, second));

  guint same = stats_register_type("HAL");
  cr_assert(eq(uint, first, same));
}

static void
_assert_every_counter_finds_its_cluster(const StatsClusterKey *sc_key, gint capacity)
{
  StatsCluster *sc = stats_cluster_new(sc_key);

  cr_assert(eq(int, sc->counter_group.capacity, capacity));
  for (gint type = 0; type < capacity; type++)
    {
      StatsCounterItem *counter = _track_counter_locked(sc, type);

      cr_assert(eq(int, counter->type, type));
      cr_assert(eq(ptr, stats_counter_get_cluster(counter), sc));
      _untrack_counter_locked(sc, type, &counter);
    }
  stats_cluster_free(sc);
}

Test(stats_cluster, test_counter_finds_its_cluster_in_every_counter_group)
{
  StatsClusterKey sc_key;

  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance");
  _assert_every_counter_finds_its_cluster(&sc_key, SC_TYPE_MAX);

  stats_cluster_single_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance");
  _assert_every_counter_finds_its_cluster(&sc_key, SC_TYPE_SINGLE_MAX);

  stats_cluster_single_key_legacy_set_with_name(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance", "name");
  _assert_every_counter_finds_its_cluster(&sc_key, SC_TYPE_SINGLE_MAX);

  stats_cluster_single_key_set(&sc_key, "name", NULL, 0);
  _assert_every_counter_finds_its_cluster(&sc_key, SC_TYPE_SINGLE_MAX);

  stats_cluster_hist_key_set(&sc_key, "name", NULL, 0);
  _assert_every_counter_finds_its_cluster(&sc_key, SC_TYPE_HIST_MAX);
}

Test(stats_cluster, test_counter_clear_keeps_the_type)
{
  StatsClusterKey sc_key;
  stats_cluster_logpipe_key_legacy_set(&sc_key, SCS_SOURCE | SCS_FILE, "id", "instance");
  StatsCluster *sc = stats_cluster_new(&sc_key);
  StatsCounterItem *counter = &sc->counters[SC_TYPE_PROCESSED];

  counter->name = g_strdup("name");
  stats_counter_clear(counter);
  cr_assert(eq(int, counter->type, SC_TYPE_PROCESSED));
  cr_assert(eq(ptr, stats_counter_get_cluster(counter), sc));
  stats_cluster_free(sc);
}

Test(stats_cluster, test_cloned_key_keeps_the_nul_bytes_of_labels)
{
  StatsClusterLabel labels[] = { stats_cluster_label_len("label", 5, "foo\0one", 7) };
  StatsClusterLabel other_labels[] = { stats_cluster_label_len("label", 5, "foo\0two", 7) };
  StatsClusterKey key, other_key, cloned;

  stats_cluster_single_key_set(&key, "name", labels, G_N_ELEMENTS(labels));
  stats_cluster_single_key_set(&other_key, "name", other_labels, G_N_ELEMENTS(other_labels));
  stats_cluster_key_clone(&cloned, &key);

  cr_assert(eq(u32, cloned.labels[0].value_len, 7));
  cr_assert(stats_cluster_key_equal(&key, &cloned));
  cr_assert(eq(uint, stats_cluster_key_hash(&key), stats_cluster_key_hash(&cloned)));
  cr_assert(not(stats_cluster_key_equal(&other_key, &cloned)));

  stats_cluster_key_cloned_free(&cloned);
}

TestSuite(stats_cluster, .init=setup, .fini = app_shutdown);
