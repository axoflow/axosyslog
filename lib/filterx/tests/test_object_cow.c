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

#include "filterx/filterx-eval.h"
#include "filterx/object-string.h"
#include "filterx/object-primitive.h"
#include "filterx/object-dict.h"
#include "filterx/filterx-config.h"
#include "filterx/json-repr.h"
#include "scratch-buffers.h"
#include "apphook.h"
#include "cfg.h"

Test(filterx_cow, test_filterx_cow_wrap_adds_an_xref_wrapper)
{
  FilterXObject *d = filterx_dict_new_bare();

  cr_assert(filterx_object_is_type(d, &FILTERX_TYPE_NAME(dict)));
  filterx_object_cow_prepare(&d);
  cr_assert(filterx_object_is_ref(d));

  filterx_object_unref(d);
}

static FilterXObject *
_attr_string(const gchar *attr)
{
  return filterx_string_new_frozen(attr);
}

static FilterXObject *
_value_string(const gchar *attr)
{
  return filterx_string_new_frozen(attr);
}

static gboolean
_unwrapped_values_equal(FilterXObject *r1, FilterXObject *r2)
{
  return filterx_ref_unwrap_ro(r1) == filterx_ref_unwrap_ro(r2);
}

Test(filterx_cow, test_filterx_cow_child_objects_are_refs_too)
{
  FilterXObject *r =
    filterx_object_from_json("{\"a\":\"a\",\"b\":\"b\",\"c\":{\"ca\":\"ca\",\"cb\":\"cb\",\"cc\":{\"cca\":\"cca\",\"ccb\":\"ccb\",\"ccc\":\"ccc\"}}}",
                             -1, NULL);

  cr_assert(filterx_object_is_ref(r));
  FilterXObject *c = filterx_object_getattr(r, _attr_string("c"));
  cr_assert(filterx_object_is_ref(c));
  FilterXObject *cc = filterx_object_getattr(c, _attr_string("cc"));
  cr_assert(filterx_object_is_ref(cc));
  FilterXObject *ccc = filterx_object_getattr(cc, _attr_string("ccc"));
  cr_assert(filterx_object_is_type(ccc, &FILTERX_TYPE_NAME(string)));

  filterx_object_unref(ccc);
  filterx_object_unref(cc);
  filterx_object_unref(c);
  filterx_object_unref(r);
}

Test(filterx_cow, test_filterx_cow_fork_creates_a_second_reference_to_the_same_object)
{
  FilterXObject *r =
    filterx_object_from_json("{\"a\":\"a\",\"b\":\"b\",\"c\":{\"ca\":\"ca\",\"cb\":\"cb\",\"cc\":{\"cca\":\"cca\",\"ccb\":\"ccb\",\"ccc\":\"ccc\"}}}",
                             -1, NULL);

  cr_assert(filterx_object_is_ref(r));
  FilterXObject *c = filterx_object_getattr(r, _attr_string("c"));
  cr_assert(filterx_object_is_ref(c));

  /* simulate an assignment */
  FilterXObject *c_comma = filterx_object_cow_fork(&c);

  /* c_comma is now referencing the same object but is a separate ref instance */
  cr_assert(ne(ptr, c, c_comma));
  cr_assert(filterx_object_is_ref(c_comma));

  /* let's access the children for both c and c_comma and compare them */

  /* c first */
  FilterXObject *cc = filterx_object_getattr(c, _attr_string("cc"));
  cr_assert(filterx_object_is_ref(cc));
  FilterXObject *ccc = filterx_object_getattr(cc, _attr_string("ccc"));
  cr_assert(filterx_object_is_type(ccc, &FILTERX_TYPE_NAME(string)));

  /* c_comma next */
  FilterXObject *c_comma_c = filterx_object_getattr(c_comma, _attr_string("cc"));
  cr_assert(filterx_object_is_ref(c_comma_c));
  FilterXObject *c_comma_cc = filterx_object_getattr(c_comma_c, _attr_string("ccc"));
  cr_assert(filterx_object_is_type(c_comma_cc, &FILTERX_TYPE_NAME(string)));

  /* access through c and c_comma still refers to the same dict, so all objects are equal */
  cr_assert(_unwrapped_values_equal(c_comma_c, cc));
  cr_assert(_unwrapped_values_equal(c_comma_cc, ccc));

  filterx_object_unref(c_comma_cc);
  filterx_object_unref(c_comma_c);
  filterx_object_unref(c_comma);
  filterx_object_unref(ccc);
  filterx_object_unref(cc);
  filterx_object_unref(c);
  filterx_object_unref(r);
}

Test(filterx_cow, test_filterx_cow_make_immediate_child_writable_creates_an_unshared_dict)
{
  FilterXObject *r =
    filterx_object_from_json("{\"a\":\"a\",\"b\":\"b\",\"c\":{\"ca\":\"ca\",\"cb\":\"cb\",\"cc\":{\"cca\":\"cca\",\"ccb\":\"ccb\",\"ccc\":\"ccc\"}}}",
                             -1, NULL);

  cr_assert(filterx_object_is_ref(r));
  FilterXObject *c = filterx_object_getattr(r, _attr_string("c"));
  cr_assert(filterx_object_is_ref(c));

  /* simulate an assignment */
  FilterXObject *c_comma = filterx_object_cow_fork(&c);

  /* c_comma is now referencing the same object but is a separate ref instance */
  cr_assert(ne(ptr, c, c_comma));
  cr_assert(filterx_object_is_ref(c_comma));

  FilterXObject *c_comma_bak = c_comma;
  cr_assert(not(filterx_object_is_dirty(c_comma)));

  /* the two refs share the underlying object */
  cr_assert(eq(ptr, filterx_ref_unwrap_ro(c), filterx_ref_unwrap_ro(c_comma)));


//  /* let's mutate through c_comma */
  filterx_ref_unwrap_rw(c_comma);
//  filterx_object_cow_make_writable(&c_comma);
  /* we don't expect the ref to change, it's already our exclusive ref */
  cr_assert(eq(ptr, c_comma, c_comma_bak));

  /* the two refs now don't share the underlying object */
  cr_assert(ne(ptr, filterx_ref_unwrap_ro(c), filterx_ref_unwrap_ro(c_comma)));

  filterx_object_unref(c_comma);
  filterx_object_unref(c);
  filterx_object_unref(r);
}

Test(filterx_cow, test_filterx_cow_make_grandchild_writable_creates_an_unshared_tree_of_dicts_from_the_top)
{
  const gchar *orig_json =
    "{\"a\":\"a\",\"b\":\"b\",\"c\":{\"ca\":\"ca\",\"cb\":\"cb\",\"cc\":{\"cca\":\"cca\",\"ccb\":\"ccb\",\"ccc\":\"ccc\"}}}";
  FilterXObject *r = filterx_object_from_json(orig_json, -1, NULL);

  cr_assert(filterx_object_is_ref(r));
  FilterXObject *c = filterx_object_getattr(r, _attr_string("c"));
  cr_assert(filterx_object_is_ref(c));
  cr_assert(filterx_weakref_is_set(&((FilterXRef *) c)->parent_container));

  /* simulate an assignment */
  FilterXObject *c_comma = filterx_object_cow_fork(&c);
  cr_assert(ne(ptr, c, c_comma));
  cr_assert(not(filterx_weakref_is_set(&((FilterXRef *) c_comma)->parent_container)));

  /* cc */
  FilterXObject *cc = filterx_object_getattr(c, _attr_string("cc"));
  cr_assert(filterx_object_is_ref(cc));
  cr_assert(filterx_weakref_is_set_to(&((FilterXRef *) cc)->parent_container, c));

  filterx_object_unref(c);
  filterx_object_unref(cc);
  /* c'c */
  FilterXObject *c_comma_c = filterx_object_getattr(c_comma, _attr_string("cc"));
  cr_assert(filterx_object_is_ref(c_comma_c));
  cr_assert(filterx_weakref_is_set_to(&((FilterXRef *) c_comma_c)->parent_container, c_comma));

  /* let's mutate through c_comma_c */
  FilterXObject *c_comma_c_bak = c_comma_c;
  filterx_ref_unwrap_rw(c_comma_c);
  /* we don't expect the ref to change, it's already our exclusive ref */
  cr_assert(eq(ptr, c_comma_c, c_comma_c_bak));

  FilterXObject *changed_string = _value_string("ccc-changed");
  cr_assert(filterx_object_setattr(c_comma_c, _attr_string("ccc"), &changed_string));

  GString *r_json = scratch_buffers_alloc();
  GString *c_comma_json = scratch_buffers_alloc();
  cr_assert(filterx_object_to_json(r, r_json));
  cr_assert(filterx_object_to_json(c_comma, c_comma_json));

//  cr_assert(eq(str, c_comma_json->str, orig_json));
  cr_assert(eq(str, r_json->str, orig_json));

  filterx_object_unref(c_comma_c);
  filterx_object_unref(c_comma);
  filterx_object_unref(r);
}

Test(filterx_cow, test_filterx_cow_write_through_floating_ref_lands_in_its_own_slot_despite_aliasing_siblings)
{
  FilterXObject *r = filterx_object_from_json("{\"a\":{\"dataset\":\"ds\"}}", -1, NULL);
  cr_assert(filterx_object_is_ref(r));

  /* d.b = d.a: "a" and "b" become sibling xrefs sharing the same dict */
  FilterXObject *a = filterx_object_getattr(r, _attr_string("a"));
  FilterXObject *b_value = filterx_object_cow_fork2(a, NULL);
  cr_assert(filterx_object_setattr(r, _attr_string("b"), &b_value));
  filterx_object_unref(b_value);

  /* simulate an assignment (e.g. the variable copy at a log path fork point) */
  FilterXObject *r_comma = filterx_object_copy(r);

  /* the first write through d.b: getattr returns a floating stand-in for the
   * stored xref as r_comma is shared, the write must land in "b", not "a" */
  FilterXObject *b = filterx_object_getattr(r_comma, _attr_string("b"));
  FilterXObject *changed_string = _value_string("changed");
  cr_assert(filterx_object_setattr(b, _attr_string("dataset"), &changed_string));
  filterx_object_unref(changed_string);
  filterx_object_unref(b);

  GString *r_comma_json = scratch_buffers_alloc();
  GString *r_json = scratch_buffers_alloc();
  cr_assert(filterx_object_to_json(r_comma, r_comma_json));
  cr_assert(filterx_object_to_json(r, r_json));

  cr_assert(eq(str, r_comma_json->str, "{\"a\":{\"dataset\":\"ds\"},\"b\":{\"dataset\":\"changed\"}}"));
  cr_assert(eq(str, r_json->str, "{\"a\":{\"dataset\":\"ds\"},\"b\":{\"dataset\":\"ds\"}}"));

  filterx_object_unref(r_comma);
  filterx_object_unref(r);
}

Test(filterx_cow, test_filterx_cow_write_through_floating_ref_lands_in_its_own_index_despite_aliasing_siblings)
{
  FilterXObject *r = filterx_object_from_json("[{\"dataset\":\"ds\"}]", -1, NULL);
  cr_assert(filterx_object_is_ref(r));

  /* l[1] = l[0]: the two elements become sibling xrefs sharing the same dict */
  FilterXObject *zero = filterx_integer_new(0);
  FilterXObject *one = filterx_integer_new(1);
  FilterXObject *first = filterx_object_get_subscript(r, zero);
  FilterXObject *second_value = filterx_object_cow_fork2(first, NULL);
  cr_assert(filterx_object_set_subscript(r, one, &second_value));
  filterx_object_unref(second_value);

  FilterXObject *r_comma = filterx_object_copy(r);

  FilterXObject *second = filterx_object_get_subscript(r_comma, one);
  FilterXObject *changed_string = _value_string("changed");
  cr_assert(filterx_object_setattr(second, _attr_string("dataset"), &changed_string));
  filterx_object_unref(changed_string);
  filterx_object_unref(second);

  GString *r_comma_json = scratch_buffers_alloc();
  GString *r_json = scratch_buffers_alloc();
  cr_assert(filterx_object_to_json(r_comma, r_comma_json));
  cr_assert(filterx_object_to_json(r, r_json));

  cr_assert(eq(str, r_comma_json->str, "[{\"dataset\":\"ds\"},{\"dataset\":\"changed\"}]"));
  cr_assert(eq(str, r_json->str, "[{\"dataset\":\"ds\"},{\"dataset\":\"ds\"}]"));

  filterx_object_unref(one);
  filterx_object_unref(zero);
  filterx_object_unref(r_comma);
  filterx_object_unref(r);
}

static void
_assert_string_attr(FilterXObject *dict, const gchar *attr, const gchar *expected)
{
  FilterXObject *value = filterx_object_getattr(dict, _attr_string(attr));
  cr_assert(not(zero(ptr, value)));
  assert_object_str_equals(value, expected);
  filterx_object_unref(value);
}

Test(filterx_cow, test_filterx_cow_frozen_value_keeps_its_fx_ref_cnt_and_is_copied_on_write)
{
  FilterXObject *literal = filterx_object_from_json("{\"a\":\"a\",\"c\":{\"ca\":\"ca\"}}", -1, NULL);
  filterx_config_freeze_object(configuration, &literal);

  FilterXObject *value = filterx_ref_unwrap_ro(literal);
  cr_assert(filterx_object_is_preserved(value));
  GAtomicCounter *fx_ref_cnt = &((FilterXMutableObject *) value)->fx_ref_cnt;
  gint fx_ref_cnt_before = g_atomic_counter_get(fx_ref_cnt);

  /* what evaluating a mutable literal does: a new xref to the frozen value,
   * which leaves its fx_ref_cnt alone */
  FilterXObject *copy = filterx_object_cow_fork2(filterx_object_ref(literal), NULL);
  cr_assert(ne(ptr, copy, literal));
  cr_assert(eq(ptr, filterx_ref_unwrap_ro(copy), value));
  cr_assert(eq(int, g_atomic_counter_get(fx_ref_cnt), fx_ref_cnt_before));

  /* freeing an xref that still points at the frozen value leaves it alone too */
  FilterXObject *unwritten = filterx_object_cow_fork2(filterx_object_ref(literal), NULL);
  filterx_object_unref(unwritten);
  cr_assert(eq(int, g_atomic_counter_get(fx_ref_cnt), fx_ref_cnt_before));

  /* a write through it copies the frozen value all the same */
  FilterXObject *new_value = _value_string("changed");
  cr_assert(filterx_object_setattr(copy, _attr_string("a"), &new_value));
  filterx_object_unref(new_value);
  cr_assert(ne(ptr, filterx_ref_unwrap_ro(copy), value));

  /* and so does a write into a child of the frozen value */
  FilterXObject *c = filterx_object_getattr(copy, _attr_string("c"));
  new_value = _value_string("changed");
  cr_assert(filterx_object_setattr(c, _attr_string("ca"), &new_value));
  filterx_object_unref(new_value);
  filterx_object_unref(c);

  _assert_string_attr(copy, "a", "changed");
  FilterXObject *copy_c = filterx_object_getattr(copy, _attr_string("c"));
  _assert_string_attr(copy_c, "ca", "changed");
  filterx_object_unref(copy_c);

  /* the literal is intact */
  _assert_string_attr(literal, "a", "a");
  FilterXObject *literal_c = filterx_object_getattr(literal, _attr_string("c"));
  _assert_string_attr(literal_c, "ca", "ca");
  filterx_object_unref(literal_c);

  filterx_object_unref(copy);
  cr_assert(eq(int, g_atomic_counter_get(fx_ref_cnt), fx_ref_cnt_before));
}

/*
 * A container ("source") with a child, which has a child too ("deep").
 */
static const gchar *nested_containers[] =
{
  "{\"child\":{\"leaf\":\"0\",\"deep\":{\"leaf\":\"0\"}}}",
  "[{\"leaf\":\"0\",\"deep\":{\"leaf\":\"0\"}}]",
};

static FilterXObject *
_nested_container_new(gsize index)
{
  FilterXObject *source = filterx_object_from_json(nested_containers[index], -1, NULL);
  cr_assert(not(zero(ptr, source)));
  return source;
}

static FilterXObject *
_child_key(FilterXObject *container)
{
  if (filterx_object_is_type_or_ref(container, &FILTERX_TYPE_NAME(dict)))
    return _attr_string("child");
  return filterx_integer_new(0);
}

static FilterXObject *
_get_child(FilterXObject *container)
{
  FilterXObject *key = _child_key(container);
  FilterXObject *child = filterx_object_get_subscript(container, key);
  cr_assert(filterx_object_is_ref(child));
  filterx_object_unref(key);
  return child;
}

static void
_set_leaf(FilterXObject *dict, const gchar *value)
{
  FilterXObject *new_value = _value_string(value);
  cr_assert(filterx_object_setattr(dict, _attr_string("leaf"), &new_value));
  filterx_object_unref(new_value);
}

static void
_write_to_child(FilterXObject *container, const gchar *value)
{
  FilterXObject *child = _get_child(container);
  _set_leaf(child, value);
  filterx_object_unref(child);
}

static void
_write_to_deep_child(FilterXObject *container, const gchar *value)
{
  FilterXObject *child = _get_child(container);
  FilterXObject *deep = filterx_object_getattr(child, _attr_string("deep"));
  filterx_object_unref(child);

  cr_assert(filterx_object_is_ref(deep));
  _set_leaf(deep, value);
  filterx_object_unref(deep);
}

/* copy = source, and a write to the copy, which then has a dict or a list of its own */
static FilterXObject *
_copy_and_add_value(FilterXObject *source)
{
  FilterXObject *copy = filterx_object_copy(source);
  FilterXObject *new_value = _value_string("new");

  if (filterx_object_is_type_or_ref(copy, &FILTERX_TYPE_NAME(dict)))
    cr_assert(filterx_object_setattr(copy, _attr_string("new"), &new_value));
  else
    cr_assert(filterx_object_set_subscript(copy, NULL, &new_value));
  filterx_object_unref(new_value);

  cr_assert(not(_unwrapped_values_equal(source, copy)));
  return copy;
}

/* what the end of an evaluation does with the xrefs that are parents */
static void
_release_weak_refs(void)
{
  g_ptr_array_set_size(filterx_eval_get_context()->weak_refs, 0);
}

/* without a lookup of the children, which can change the stored xrefs */
static void
_assert_leaves(FilterXObject *container, const gchar *child_leaf, const gchar *deep_leaf)
{
  GString *json = scratch_buffers_alloc();
  GString *expected = scratch_buffers_alloc();

  cr_assert(filterx_object_to_json(container, json));
  g_string_printf(expected, "{\"leaf\":\"%s\",\"deep\":{\"leaf\":\"%s\"}}", child_leaf, deep_leaf);
  cr_assert(strstr(json->str, expected->str) != NULL, "%s is not in %s", expected->str, json->str);
}

Test(filterx_cow, test_filterx_cow_write_to_child_through_the_copy)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);

      _write_to_child(copy, "copy");
      _assert_leaves(source, "0", "0");
      _assert_leaves(copy, "copy", "0");

      _write_to_child(source, "source");
      _assert_leaves(source, "source", "0");
      _assert_leaves(copy, "copy", "0");

      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_through_the_source)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);

      _write_to_child(source, "source");
      _assert_leaves(source, "source", "0");
      _assert_leaves(copy, "0", "0");

      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_through_the_copy_after_the_source_was_written)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = filterx_object_copy(source);

      /* the source gets a new dict or list, so the copy is left with the one
       * whose children have the source as their parent_container */
      _write_to_child(source, "source");

      filterx_object_set_dirty(source, FALSE);
      filterx_object_set_dirty(copy, FALSE);
      _write_to_child(copy, "copy");
      cr_assert(filterx_object_is_dirty(copy));
      cr_assert(not(filterx_object_is_dirty(source)));
      _assert_leaves(source, "source", "0");
      _assert_leaves(copy, "copy", "0");

      _write_to_deep_child(copy, "copy");
      _assert_leaves(source, "source", "0");
      _assert_leaves(copy, "copy", "copy");

      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_through_a_third_copy)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *second = _copy_and_add_value(source);
      FilterXObject *third = _copy_and_add_value(second);

      _write_to_child(third, "third");
      _assert_leaves(source, "0", "0");
      _assert_leaves(second, "0", "0");
      _assert_leaves(third, "third", "0");

      _write_to_child(second, "second");
      _write_to_child(source, "source");
      _assert_leaves(source, "source", "0");
      _assert_leaves(second, "second", "0");
      _assert_leaves(third, "third", "0");

      filterx_object_unref(third);
      filterx_object_unref(second);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_that_is_shared_two_levels_deep)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);

      _write_to_deep_child(copy, "copy");
      _assert_leaves(source, "0", "0");
      _assert_leaves(copy, "0", "copy");

      _write_to_child(copy, "copy");
      _write_to_deep_child(source, "source");
      _assert_leaves(source, "0", "source");
      _assert_leaves(copy, "copy", "copy");

      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_after_the_source_is_freed)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);
      _release_weak_refs();
      filterx_object_unref(source);

      _write_to_child(copy, "copy");
      _write_to_deep_child(copy, "copy");
      _assert_leaves(copy, "copy", "copy");

      filterx_object_unref(copy);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_that_is_not_weak_referenced_any_more)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);
      _release_weak_refs();

      _write_to_child(copy, "copy");
      _assert_leaves(source, "0", "0");
      _assert_leaves(copy, "copy", "0");

      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_after_the_copy_is_freed)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *child = _get_child(source);
      FilterXObject *child_value = filterx_ref_unwrap_ro(child);
      filterx_object_unref(child);

      FilterXObject *copy = _copy_and_add_value(source);
      filterx_object_unref(copy);

      filterx_object_set_dirty(source, FALSE);
      child = _get_child(source);
      _set_leaf(child, "source");
      _assert_leaves(source, "source", "0");
      cr_assert(filterx_object_is_dirty(source));

      /* nothing shares the child any more, so the write does not copy it */
      cr_assert(eq(ptr, filterx_ref_unwrap_ro(child), child_value));

      filterx_object_unref(child);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_that_the_other_container_has_dropped)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);
      FilterXObject *other_copy = _copy_and_add_value(source);
      FilterXObject *key = _child_key(source);

      cr_assert(filterx_object_unset_key(source, key));
      _write_to_child(copy, "copy");
      _assert_leaves(copy, "copy", "0");
      _assert_leaves(other_copy, "0", "0");

      FilterXObject *new_value = _value_string("replaced");
      cr_assert(filterx_object_set_subscript(copy, key, &new_value));
      filterx_object_unref(new_value);
      _write_to_child(other_copy, "other");
      _assert_leaves(other_copy, "other", "0");

      filterx_object_unref(key);
      filterx_object_unref(other_copy);
      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_writes_through_two_reads_of_the_same_child)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);

      FilterXObject *first = _get_child(copy);
      FilterXObject *second = _get_child(copy);
      _set_leaf(second, "second");
      _assert_leaves(copy, "second", "0");
      _set_leaf(first, "first");
      _assert_leaves(copy, "first", "0");
      _assert_leaves(source, "0", "0");

      filterx_object_unref(second);
      filterx_object_unref(first);
      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_own_child_xref_of_a_heap_container_is_on_the_heap)
{
  FilterXAllocator arena = { 0 };
  filterx_allocator_init_ext(&arena, FILTERX_ALLOCATOR_ID_PRIVATE, 1024);

  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);
      FilterXObject *key = _child_key(copy);

      FilterXAllocatorState allocator_state;
      filterx_eval_switch_allocator(&arena, &allocator_state);
      FilterXObject *child = filterx_object_get_subscript(copy, key);
      filterx_eval_restore_allocator(&allocator_state);
      cr_assert(filterx_object_is_ref(child));
      cr_assert(not(filterx_object_is_allocator_resident(child)));

      filterx_object_unref(child);
      filterx_object_unref(key);
      filterx_object_unref(copy);
      filterx_object_unref(source);
    }

  filterx_allocator_clear(&arena);
}

Test(filterx_cow, test_filterx_cow_write_to_child_of_the_bare_container)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *source = _nested_container_new(i);
      FilterXObject *copy = _copy_and_add_value(source);

      /* the way of a function that walks a container and changes its children */
      _write_to_child(filterx_ref_unwrap_rw(copy), "copy");
      _assert_leaves(source, "0", "0");
      _assert_leaves(copy, "copy", "0");

      filterx_object_unref(copy);
      filterx_object_unref(source);
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_of_a_copied_literal)
{
  for (gsize i = 0; i < G_N_ELEMENTS(nested_containers); i++)
    {
      FilterXObject *literal = _nested_container_new(i);
      filterx_config_freeze_object(configuration, &literal);

      FilterXObject *first = _copy_and_add_value(literal);
      FilterXObject *second = _copy_and_add_value(literal);

      _write_to_child(first, "first");
      _write_to_deep_child(second, "second");
      _assert_leaves(literal, "0", "0");
      _assert_leaves(first, "first", "0");
      _assert_leaves(second, "0", "second");

      filterx_object_unref(first);
      filterx_object_unref(second);
      _release_weak_refs();
      _assert_leaves(literal, "0", "0");
    }
}

Test(filterx_cow, test_filterx_cow_write_to_child_that_was_moved_out_of_the_copy)
{
  FilterXObject *source = _nested_container_new(0);
  FilterXObject *copy = _copy_and_add_value(source);

  FilterXObject *moved = filterx_object_move_key(copy, _attr_string("child"));
  cr_assert(not(filterx_object_is_key_set(copy, _attr_string("child"))));

  _set_leaf(moved, "moved");
  _assert_leaves(source, "0", "0");

  FilterXObject *other = filterx_dict_new();
  cr_assert(filterx_object_setattr(other, _attr_string("child"), &moved));
  filterx_object_unref(moved);
  _assert_leaves(other, "moved", "0");

  _write_to_child(other, "other");
  _write_to_child(source, "source");
  _assert_leaves(other, "other", "0");
  _assert_leaves(source, "source", "0");

  filterx_object_unref(other);
  filterx_object_unref(copy);
  filterx_object_unref(source);
}

static void
_set_string_attr(FilterXObject *dict, const gchar *attr, const gchar *value)
{
  FilterXObject *new_value = _value_string(value);
  cr_assert(filterx_object_setattr(dict, _attr_string(attr), &new_value));
  filterx_object_unref(new_value);
}

/* a copy of @r made for a write, as the first write through a copy of a variable does */
static FilterXObject *
_copy_and_write(FilterXObject *r)
{
  FilterXObject *copy = filterx_object_copy(r);
  _set_string_attr(copy, "a", "written");
  cr_assert(ne(ptr, filterx_ref_unwrap_ro(copy), filterx_ref_unwrap_ro(r)));
  return copy;
}

Test(filterx_cow, test_filterx_cow_copy_grows_past_the_table_it_was_copied_with)
{
  FilterXObject *r = filterx_object_from_json("{\"a\":\"a\",\"c\":{\"ca\":\"ca\"}}", -1, NULL);
  FilterXObject *copy = _copy_and_write(r);

  for (gint i = 0; i < 64; i++)
    {
      gchar key[16];
      g_snprintf(key, sizeof(key), "key%d", i);
      FilterXObject *k = filterx_string_new(key, -1);
      FilterXObject *v = filterx_integer_new(i);
      cr_assert(filterx_object_set_subscript(copy, k, &v));
      filterx_object_unref(v);
      filterx_object_unref(k);
    }

  guint64 len;
  cr_assert(filterx_object_len(copy, &len));
  cr_assert(eq(int, len, 66));
  FilterXObject *copy_a = filterx_object_getattr(copy, _attr_string("a"));
  assert_object_json_equals(copy_a, "\"written\"");
  filterx_object_unref(copy_a);
  FilterXObject *copy_c = filterx_object_getattr(copy, _attr_string("c"));
  assert_object_json_equals(copy_c, "{\"ca\":\"ca\"}");
  filterx_object_unref(copy_c);
  assert_object_json_equals(r, "{\"a\":\"a\",\"c\":{\"ca\":\"ca\"}}");

  filterx_object_unref(copy);
  filterx_object_unref(r);
}

static void
setup(void)
{
  app_startup();

  configuration = cfg_new_snippet();
  init_libtest_filterx();
}

static void
teardown(void)
{
  deinit_libtest_filterx();
  cfg_free(configuration);
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(filterx_cow, .init = setup, .fini = teardown);
