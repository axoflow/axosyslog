/*
 * Copyright (c) 2023 Balazs Scheidler <balazs.scheidler@axoflow.com>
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

#include "filterx/object-dict.h"
#include "filterx/object-list.h"
#include "filterx/object-primitive.h"
#include "filterx/filterx-ref.h"
#include "filterx/filterx-sequence.h"
#include "filterx/object-string.h"
#include "filterx/object-message-value.h"
#include "filterx/expr-function.h"
#include "filterx/json-repr.h"
#include "filterx/filterx-config.h"
#include "apphook.h"
#include "scratch-buffers.h"
#include "cfg.h"

Test(filterx_dict, test_filterx_object_dict_from_repr)
{
  FilterXObject *fobj;

  fobj = filterx_object_from_json("{\"foo\": \"foovalue\"}", -1, NULL);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(dict)));
  assert_object_json_equals(fobj, "{\"foo\":\"foovalue\"}");
  assert_marshaled_object(fobj, "{\"foo\":\"foovalue\"}", LM_VT_JSON);
  filterx_object_unref(fobj);

  fobj = filterx_object_from_json("[\"foo\", \"bar\"]", -1, NULL);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[\"foo\",\"bar\"]");
  assert_marshaled_object(fobj, "foo,bar", LM_VT_LIST);
  filterx_object_unref(fobj);

  fobj = filterx_object_from_json("[1, 2]", -1, NULL);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[1,2]");
  assert_marshaled_object(fobj, "[1,2]", LM_VT_JSON);
  filterx_object_unref(fobj);

  fobj = filterx_list_new_from_syslog_ng_list("\"foo\",bar", -1);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[\"foo\",\"bar\"]");
  assert_marshaled_object(fobj, "foo,bar", LM_VT_LIST);
  filterx_object_unref(fobj);

  fobj = filterx_list_new_from_syslog_ng_list("1,2", -1);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[\"1\",\"2\"]");
  assert_marshaled_object(fobj, "1,2", LM_VT_LIST);
  filterx_object_unref(fobj);

  fobj = filterx_object_from_json("[1, \"foo\"]", -1, NULL);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[1,\"foo\"]");
  assert_marshaled_object(fobj, "[1,\"foo\"]", LM_VT_JSON);
  filterx_object_unref(fobj);
}

static FilterXObject *
_exec_func(FilterXSimpleFunctionProto func, FilterXObject *arg)
{
  if (!arg)
    return func(NULL, NULL, 0);

  FilterXObject *args[] = { arg };
  FilterXObject *result = func(NULL, args, G_N_ELEMENTS(args));
  filterx_object_unref(arg);
  return result;
}

static FilterXObject *
_exec_dict_func(FilterXObject *arg)
{
  return _exec_func(filterx_dict_new_from_args, arg);
}

static FilterXObject *
_exec_list_func(FilterXObject *arg)
{
  return _exec_func(filterx_list_new_from_args, arg);
}

Test(filterx_dict, test_dict_function)
{
  FilterXObject *fobj;

  fobj = _exec_dict_func(NULL);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(dict)));
  assert_object_json_equals(fobj, "{}");
  filterx_object_unref(fobj);

  fobj = _exec_dict_func(filterx_string_new("{\"foo\": 1}", -1));
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(dict)));
  assert_object_json_equals(fobj, "{\"foo\":1}");
  filterx_object_unref(fobj);

  fobj = _exec_dict_func(filterx_message_value_new("{\"foo\": 1}", -1, LM_VT_JSON));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_dict_func(filterx_message_value_new("{\"foo\": 1}", -1, LM_VT_STRING));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_dict_func(filterx_object_from_json("{\"foo\": 1}", -1, NULL));
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(dict)));
  assert_object_json_equals(fobj, "{\"foo\":1}");
  filterx_object_unref(fobj);

  /* dict does not accept a list */
  fobj = _exec_dict_func(filterx_object_from_json("[1, 2]", -1, NULL));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_dict_func(filterx_string_new("[1, 2]", -1));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_dict_func(filterx_message_value_new("[1, 2]", -1, LM_VT_STRING));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_dict_func(filterx_message_value_new("[1, 2]", -1, LM_VT_JSON));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_dict_func(filterx_message_value_new("foo,bar", -1, LM_VT_LIST));
  cr_assert(zero(ptr, fobj));
}

Test(filterx_dict, test_list_function)
{
  FilterXObject *fobj;

  fobj = _exec_list_func(NULL);
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[]");
  filterx_object_unref(fobj);

  fobj = _exec_list_func(filterx_string_new("[1, 2]", -1));
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[1,2]");
  filterx_object_unref(fobj);

  /* no need to handle MessageValue arguments, those will be unmarshalled at
   * evaluation before passing them to the list() function */
  fobj = _exec_list_func(filterx_message_value_new("[1, 2]", -1, LM_VT_JSON));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_list_func(filterx_message_value_new("foo,bar", -1, LM_VT_LIST));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_list_func(filterx_message_value_new("[1, 2]", -1, LM_VT_STRING));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_list_func(filterx_object_from_json("[1, 2]", -1, NULL));
  cr_assert(filterx_object_is_type_or_ref(fobj, &FILTERX_TYPE_NAME(list)));
  assert_object_json_equals(fobj, "[1,2]");
  filterx_object_unref(fobj);

  fobj = _exec_list_func(filterx_object_from_json("{\"foo\":\"bar\"}", -1, NULL));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_list_func(filterx_string_new("{\"foo\":\"bar\"}", -1));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_list_func(filterx_message_value_new("{\"foo\":\"bar\"}", -1, LM_VT_STRING));
  cr_assert(zero(ptr, fobj));

  fobj = _exec_list_func(filterx_message_value_new("{\"foo\":\"bar\"}", -1, LM_VT_JSON));
  cr_assert(zero(ptr, fobj));
}

Test(filterx_dict, test_list_dedup)
{
  FilterXObject *list = _exec_list_func(filterx_string_new("[\"a\", \"b\", \"a\"]", -1));
  FilterXObject *orig_list = list;

  filterx_config_dedup_object(configuration, &list);

  cr_assert(eq(ptr, list, orig_list));

  FilterXObject *val_0 = filterx_sequence_get_subscript(list, 0);
  FilterXObject *val_1 = filterx_sequence_get_subscript(list, 1);
  FilterXObject *val_2 = filterx_sequence_get_subscript(list, 2);

  cr_assert(eq(ptr, val_0, val_2));
  cr_assert(ne(ptr, val_0, val_1));
  cr_assert(not(filterx_object_is_preserved(val_0)));

  filterx_object_unref(val_2);
  filterx_object_unref(val_1);
  filterx_object_unref(val_0);
  filterx_object_unref(list);
}

Test(filterx_dict, test_dict_dedup)
{
  FilterXObject *dict = filterx_object_from_json("{\"a\": \"a\", \"b\": \"b\", \"c\": \"a\"}", -1, NULL);
  FilterXObject *orig_dict = dict;

  filterx_config_dedup_object(configuration, &dict);

  cr_assert(eq(ptr, dict, orig_dict));

  FilterXObject *a = filterx_string_new("a", -1);
  FilterXObject *b = filterx_string_new("b", -1);
  FilterXObject *c = filterx_string_new("c", -1);

  FilterXObject *val_a = filterx_object_get_subscript(dict, a);
  FilterXObject *val_b = filterx_object_get_subscript(dict, b);
  FilterXObject *val_c = filterx_object_get_subscript(dict, c);

  cr_assert(eq(ptr, val_a, val_c));
  cr_assert(ne(ptr, val_a, val_b));
  cr_assert(not(filterx_object_is_preserved(val_a)));

  filterx_object_unref(val_c);
  filterx_object_unref(val_b);
  filterx_object_unref(val_a);
  filterx_object_unref(c);
  filterx_object_unref(b);
  filterx_object_unref(a);
  filterx_object_unref(dict);
}

Test(filterx_dict, test_list_freeze)
{
  FilterXObject *list = _exec_list_func(filterx_string_new("[\"a\", \"b\", \"a\"]", -1));
  FilterXObject *orig_list = list;

  filterx_config_freeze_object(configuration, &list);

  cr_assert(eq(ptr, list, orig_list));

  FilterXObject *val_0 = filterx_sequence_get_subscript(list, 0);
  FilterXObject *val_1 = filterx_sequence_get_subscript(list, 1);
  FilterXObject *val_2 = filterx_sequence_get_subscript(list, 2);

  cr_assert(eq(ptr, val_0, val_2));
  cr_assert(ne(ptr, val_0, val_1));
  cr_assert(filterx_object_is_preserved(val_0));

  filterx_object_unref(val_2);
  filterx_object_unref(val_1);
  filterx_object_unref(val_0);
  filterx_object_unref(list);
}

Test(filterx_dict, test_adding_to_a_frozen_floating_list_leaves_it_intact)
{
  /* a constant-folded + result is stored floating in its literal */
  FilterXObject *frozen = filterx_ref_float_unchecked(filterx_list_new());
  filterx_config_freeze_object(configuration, &frozen);

  FilterXObject *elem = filterx_integer_new(1);
  FilterXObject *other = filterx_list_new();
  cr_assert(filterx_sequence_append(other, &elem));

  FilterXObject *sum = filterx_object_add(frozen, other);
  cr_assert(not(zero(ptr, sum)));
  cr_assert(ne(ptr, sum, frozen));

  guint64 len = 1;
  cr_assert(filterx_object_len(frozen, &len));
  cr_assert(eq(u64, len, 0));

  filterx_object_unref(sum);
  filterx_object_unref(other);
  filterx_object_unref(elem);
}

Test(filterx_dict, test_dict_freeze)
{
  FilterXObject *dict = filterx_object_from_json("{\"a\": \"a\", \"b\": \"b\", \"c\": \"a\"}", -1, NULL);
  FilterXObject *orig_dict = dict;

  filterx_config_freeze_object(configuration, &dict);

  cr_assert(eq(ptr, dict, orig_dict));

  FilterXObject *a = filterx_string_new("a", -1);
  FilterXObject *b = filterx_string_new("b", -1);
  FilterXObject *c = filterx_string_new("c", -1);

  FilterXObject *val_a = filterx_object_get_subscript(dict, a);
  FilterXObject *val_b = filterx_object_get_subscript(dict, b);
  FilterXObject *val_c = filterx_object_get_subscript(dict, c);

  cr_assert(eq(ptr, val_a, val_c));
  cr_assert(ne(ptr, val_a, val_b));
  cr_assert(filterx_object_is_preserved(val_a));

  filterx_object_unref(val_c);
  filterx_object_unref(val_b);
  filterx_object_unref(val_a);
  filterx_object_unref(c);
  filterx_object_unref(b);
  filterx_object_unref(a);
  filterx_object_unref(dict);
}

Test(filterx_dict, filterx_dict_object_repr)
{
  FilterXObject *obj = filterx_object_from_json("{\"foo\": \"foovalue\"}", -1, NULL);
  GString *repr = scratch_buffers_alloc();
  g_string_assign(repr, "foo");
  cr_assert(filterx_object_repr(obj, repr));
  cr_assert(eq(str, "{\"foo\":\"foovalue\"}", repr->str));
  cr_assert(filterx_object_repr_append(obj, repr));
  cr_assert(eq(str, "{\"foo\":\"foovalue\"}{\"foo\":\"foovalue\"}", repr->str));
  filterx_object_unref(obj);
}

Test(filterx_dict, filterx_dict_array_repr)
{
  FilterXObject *obj = filterx_object_from_json("[\"foo\", \"bar\"]", -1, NULL);
  GString *repr = scratch_buffers_alloc();
  g_string_assign(repr, "foo");
  cr_assert(filterx_object_repr(obj, repr));
  cr_assert(eq(str, repr->str, "[\"foo\",\"bar\"]"));
  cr_assert(filterx_object_repr_append(obj, repr));
  cr_assert(eq(str, repr->str, "[\"foo\",\"bar\"][\"foo\",\"bar\"]"));
  filterx_object_unref(obj);
}

Test(filterx_dict, filterx_dict_object_copying_double)
{
  FilterXObject *obj = filterx_object_from_json("{\"foo\": 3.14}", -1, NULL);
  FilterXObject *obj_clone = filterx_object_copy(obj);
  cr_assert(not(zero(ptr, obj_clone)));
  filterx_object_unref(obj_clone);
  filterx_object_unref(obj);
}

Test(filterx_dict, move_key_on_empty_dict_returns_null)
{
  FilterXObject *dict = filterx_dict_new();
  cr_assert(not(zero(ptr, dict)));

  FilterXObject *key = filterx_string_new("foo", -1);
  FilterXObject *moved = filterx_object_move_key(dict, key);
  cr_assert(zero(ptr, moved));

  filterx_object_unref(key);
  filterx_object_unref(dict);
}

static void
_assert_hinted_read(FilterXObject *dict, FilterXObject *attr, gint orig_hint,
                    const gchar *expected_value, gint expected_hint)
{
  GAtomicCounter hint = { orig_hint };
  FilterXObject *value = filterx_object_getattr_hinted(dict, attr, &hint);

  cr_assert(not(zero(ptr, value)));
  cr_assert(eq(str, filterx_string_get_value_as_cstr(value), expected_value));
  cr_assert(eq(int, g_atomic_counter_get(&hint), expected_hint));
  filterx_object_unref(value);
}

static void
_assert_hinted_read_finds_nothing(FilterXObject *dict, FilterXObject *attr, gint orig_hint)
{
  GAtomicCounter hint = { orig_hint };

  cr_assert(zero(ptr, filterx_object_getattr_hinted(dict, attr, &hint)));
  cr_assert(eq(int, g_atomic_counter_get(&hint), orig_hint));
}

Test(filterx_dict, hinted_read_finds_the_key_with_any_hint)
{
  FilterXObject *dict = filterx_object_from_json("{\"a\": \"A\", \"b\": \"B\", \"c\": \"C\"}", -1, NULL);
  FilterXObject *b = filterx_string_new("b", -1);
  const gint hints[] = { 0, 1, 2, 3, G_MAXINT32, -1, G_MININT32 };

  for (gsize i = 0; i < G_N_ELEMENTS(hints); i++)
    _assert_hinted_read(dict, b, hints[i], "B", 1);

  filterx_object_unref(b);
  filterx_object_unref(dict);
}

Test(filterx_dict, hinted_read_of_a_key_that_was_unset)
{
  FilterXObject *dict = filterx_object_from_json("{\"a\": \"A\", \"b\": \"B\"}", -1, NULL);
  FilterXObject *b = filterx_string_new("b", -1);

  cr_assert(filterx_object_unset_key(dict, b));
  _assert_hinted_read_finds_nothing(dict, b, 1);

  FilterXObject *new_value = filterx_string_new("new B", -1);
  cr_assert(filterx_object_set_subscript(dict, b, &new_value));
  filterx_object_unref(new_value);
  _assert_hinted_read(dict, b, 1, "new B", 2);

  filterx_object_unref(b);
  filterx_object_unref(dict);
}

Test(filterx_dict, hinted_read_of_an_empty_dict_finds_nothing)
{
  FilterXObject *dict = filterx_dict_new();
  FilterXObject *a = filterx_string_new("a", -1);

  _assert_hinted_read_finds_nothing(dict, a, 0);

  filterx_object_unref(a);
  filterx_object_unref(dict);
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
  scratch_buffers_explicit_gc();
  deinit_libtest_filterx();
  app_shutdown();
}

Test(filterx_dict, test_empty_dict_membership_is_false)
{
  FilterXObject *dict = filterx_dict_new();
  FilterXObject *member = filterx_string_new("foo", -1);

  FilterXObject *result = filterx_object_is_member_of(dict, member);
  gboolean is_member = TRUE;
  cr_assert(not(zero(ptr, result)));
  cr_assert(filterx_boolean_unwrap(result, &is_member));
  cr_assert(not(is_member));

  filterx_object_unref(result);
  filterx_object_unref(member);
  filterx_object_unref(dict);
}

TestSuite(filterx_dict, .init = setup, .fini = teardown);
