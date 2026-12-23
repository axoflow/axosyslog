/*
 * Copyright (c) 2026 Axoflow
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

#include "apphook.h"
#include "stats/stats-cluster.h"
#include "stats/stats-cluster-single.h"
#include "stats/stats-counter.h"
#include "stats/stats-registry.h"

static void
_set_single_key(StatsClusterKey *sc_key, StatsClusterLabel *label, const gchar *value)
{
  *label = stats_cluster_label("label", value);
  stats_cluster_single_key_set(sc_key, "test_counter", label, 1);
}

static StatsCounterItem *
_register(const StatsClusterKey *sc_key)
{
  StatsCounterItem *counter = NULL;

  stats_lock();
  {
    stats_register_counter(0, sc_key, SC_TYPE_SINGLE_VALUE, &counter);
  }
  stats_unlock();
  cr_assert(not(zero(ptr, counter)));
  return counter;
}

static void
_unregister(StatsCounterItem **counter)
{
  stats_lock();
  {
    stats_unregister_counter_item(counter);
  }
  stats_unlock();
  cr_assert(zero(ptr, *counter));
}

static gboolean
_remove_cluster(const StatsClusterKey *sc_key)
{
  gboolean removed;

  stats_lock();
  {
    removed = stats_remove_cluster(sc_key);
  }
  stats_unlock();
  return removed;
}

Test(stats_counter_item, unregister_releases_the_cluster)
{
  StatsClusterKey sc_key;
  StatsClusterLabel label;
  _set_single_key(&sc_key, &label, "value");

  StatsCounterItem *counter = _register(&sc_key);
  cr_assert(not(_remove_cluster(&sc_key)));

  _unregister(&counter);
  cr_assert(_remove_cluster(&sc_key));
}

Test(stats_counter_item, unregister_is_null_safe)
{
  StatsCounterItem *counter = NULL;

  _unregister(&counter);
}

Test(stats_counter_item, unregister_works_after_the_labels_of_the_key_changed)
{
  StatsClusterKey sc_key;
  StatsClusterLabel label;
  gchar value[] = "before";
  _set_single_key(&sc_key, &label, value);

  StatsCounterItem *counter = _register(&sc_key);

  _set_single_key(&sc_key, &label, "after");
  stats_lock();
  {
    stats_unregister_counter(&sc_key, SC_TYPE_SINGLE_VALUE, &counter);
  }
  stats_unlock();
  cr_assert(zero(ptr, counter));

  _set_single_key(&sc_key, &label, "before");
  cr_assert(_remove_cluster(&sc_key));
}

Test(stats_counter_item, the_cluster_is_kept_until_its_last_user_unregisters)
{
  StatsClusterKey sc_key;
  StatsClusterLabel label;
  _set_single_key(&sc_key, &label, "value");

  StatsCounterItem *first = _register(&sc_key);
  StatsCounterItem *second = _register(&sc_key);
  cr_assert(eq(ptr, first, second));
  stats_counter_inc(first);

  _unregister(&first);
  cr_assert(not(_remove_cluster(&sc_key)));
  cr_assert(eq(sz, stats_counter_get(second), 1));

  _unregister(&second);
  cr_assert(_remove_cluster(&sc_key));
}

Test(stats_counter_item, unregister_an_internal_registration_that_got_an_external_counter)
{
  StatsClusterKey sc_key;
  StatsClusterLabel label;
  atomic_gssize external;
  atomic_gssize_set(&external, 42);
  _set_single_key(&sc_key, &label, "value");

  stats_lock();
  {
    stats_register_external_counter(0, &sc_key, SC_TYPE_SINGLE_VALUE, &external);
  }
  stats_unlock();

  StatsCounterItem *counter = _register(&sc_key);
  cr_assert(counter->external);
  cr_assert(eq(sz, stats_counter_get(counter), 42));
  _unregister(&counter);

  stats_lock();
  {
    stats_unregister_external_counter(&sc_key, SC_TYPE_SINGLE_VALUE, &external);
  }
  stats_unlock();
  cr_assert(_remove_cluster(&sc_key));
}

Test(stats_counter_item, unregister_a_dynamic_counter)
{
  StatsClusterKey sc_key;
  StatsClusterLabel label;
  StatsCounterItem *counter = NULL;
  _set_single_key(&sc_key, &label, "value");

  stats_lock();
  {
    stats_register_dynamic_counter(0, &sc_key, SC_TYPE_SINGLE_VALUE, &counter);
  }
  stats_unlock();
  cr_assert(not(zero(ptr, counter)));

  _unregister(&counter);
  cr_assert(_remove_cluster(&sc_key));
}

TestSuite(stats_counter_item, .init = app_startup, .fini = app_shutdown);
