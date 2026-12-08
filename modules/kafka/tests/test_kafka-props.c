/*
 * Copyright (c) 2019 Balabit
 * Copyright (c) 2019 Balazs Scheidler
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
#include "libtest/grab-logging.h"

#include "kafka-props.h"
#include "messages.h"
#include "logmsg/logmsg.h"

static KafkaProperty *
_get_nth_prop(GList *prop_list, gint n)
{
  cr_assert(not(zero(ptr, prop_list)));
  return (KafkaProperty *) g_list_nth(prop_list, n)->data;
}

static void
_assert_nth_prop_equals(GList *prop_list, gint n, const gchar *name, const gchar *value)
{
  KafkaProperty *prop = _get_nth_prop(prop_list, n);
  cr_assert(eq(str, prop->name, name),
            "name does not match in the %d. element of the property, value=%s, expected=%s",
            n, prop->name, name);
  cr_assert(eq(str, prop->value, value),
            "value does not match in the %d. element of the property, value=%s, expected=%s",
            n, prop->value, value);
}

Test(kafka_props, kafka_prop_new_allocates_a_prop)
{
  KafkaProperty *prop;

  prop = kafka_property_new("name", "value");
  cr_assert(eq(str, prop->name, "name"));
  cr_assert(eq(str, prop->value, "value"));
  kafka_property_free(prop);
}

Test(kafka_props, kafka_prop_list_allocation_and_destruction)
{
  GList *pl = NULL;

  pl = g_list_append(pl, kafka_property_new("name1", "value1"));
  pl = g_list_append(pl, kafka_property_new("name2", "value2"));
  pl = g_list_append(pl, kafka_property_new("name3", "value3"));

  _assert_nth_prop_equals(pl, 2, "name3", "value3");
  _assert_nth_prop_equals(pl, 1, "name2", "value2");
  _assert_nth_prop_equals(pl, 0, "name1", "value1");

  kafka_property_list_free(pl);
}

Test(kafka_props, find_not_empty_uses_the_last_property_with_the_name)
{
  GList *pl = NULL;

  pl = g_list_append(pl, kafka_property_new("group.id", ""));
  pl = g_list_append(pl, kafka_property_new("other", "x"));
  pl = g_list_append(pl, kafka_property_new("group.id", "team"));
  KafkaProperty *found = kafka_property_list_find_not_empty(pl, "group.id");
  cr_assert(not(zero(ptr, found)));
  cr_assert(eq(str, found->value, "team"));

  pl = g_list_append(pl, kafka_property_new("group.id", ""));
  cr_assert(zero(ptr, kafka_property_list_find_not_empty(pl, "group.id")));
  cr_assert(zero(ptr, kafka_property_list_find_not_empty(pl, "missing")));

  kafka_property_list_free(pl);
}
