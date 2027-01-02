/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2024 László Várady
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

#include "filterx/object-dict.h"
#include "filterx/object-list.h"
#include "filterx/filterx-mapping.h"
#include "filterx/filterx-sequence.h"
#include "filterx/object-extractor.h"
#include "filterx/object-string.h"
#include "filterx/object-message-value.h"
#include "filterx/json-repr.h"
#include "filterx/filterx-object.h"
#include "filterx/filterx-eval.h"
#include "utf8utils.h"
#include "str-format.h"
#include "str-utils.h"
#include "scratch-buffers.h"
#include "compat/pow2.h"

/* hash table implementation inspired by Python's own dict implementation,
 * as described in
 *
 * https://github.com/python/cpython/blob/main/Objects/dictobject.c
 */

typedef struct _FilterXDictEntry
{
  FilterXObject *key;
  FilterXObject *value;
} FilterXDictEntry;

static inline void
filterx_dict_entry_clear(FilterXDictEntry *entry)
{
  filterx_object_unref(entry->key);
  filterx_ref_unset_parent_container(entry->value);
  filterx_object_unref(entry->value);
  entry->key = entry->value = NULL;
}

/* index into the indices array, always positive */
typedef guint32 FilterXDictIndexSlot;
/* index into the entries array, can be negative because of the special values */
typedef gint32 FilterXDictEntrySlot;
enum
{
  FXD_IX_EMPTY = -1,
  FXD_IX_DUMMY = -2,
  /* any value >= is an actual index into the entries table */
};

#define FILTERX_DICT_MAX_SIZE G_MAXINT32
#define FILTERX_DICT_INDEX_SLOT_NONE G_MAXUINT32
#define FILTERX_DICT_MIN_SIZE 16

typedef gboolean (*FilterXDictForeachFunc)(FilterXObject **, FilterXObject **, gpointer);
typedef struct _FilterXDictTable
{
  /* size of the table index, always a power of 2 */
  guint32 size;
  /* mask to get the valuable bits from a hash to get under size (e.g. one less than size) */
  guint32 mask;
  /* size of the entries array */
  guint32 entries_size;
  /* number of actual entries in the entries array */
  guint32 entries_num;
  /* how many of the entries are empty */
  guint32 entries_empty;
  /* size of the index in _bytes */
  guint32 index_size_bytes;
  guint8 element_size;

  /* indices can be an array of gint8, gint16, gint32 depending on the hash
   * table size, number of elements matches "size" */

  gchar indices[0];

  /* NOTE: after indices, we have the actual entries, e.g.  as if we had the
   * following declaration at the end of this struct.  The number of
   * elements is up to entries_size, normally the 2/3 of size
   *
   *      FilterXDictEntry entries[entries_size];
   */
} FilterXDictTable;


static inline gint
_table_index_element_size(gsize table_size)
{
  if (table_size < 256)
    return 1;
  if (table_size < 65536)
    return 2;
  if (table_size < G_MAXUINT32)
    return 4;
  return 8;
}

static inline gsize
_table_usable_entries(gsize table_size)
{
  return (table_size << 1) / 3;
}

/* get the value of an index entry, -> entry_slot */
static inline FilterXDictEntrySlot
_table_get_index_entry(FilterXDictTable *table, FilterXDictIndexSlot slot)
{
  gint element_size = table->element_size;
  if (element_size == 1)
    {
      gint8 *indices = (gint8 *) table->indices;
      return indices[slot];
    }
  else if (element_size == 2)
    {
      gint16 *indices = (gint16 *) table->indices;
      return indices[slot];
    }
  else if (element_size == 4)
    {
      gint32 *indices = (gint32 *) table->indices;
      return indices[slot];
    }
  else if (element_size == 8)
    {
      gint64 *indices = (gint64 *) table->indices;
      return indices[slot];
    }
  g_assert_not_reached();
}

/* set the value of an index entry, := entry_slot */
static inline void
_table_set_index_entry(FilterXDictTable *table, gsize index, FilterXDictEntrySlot value)
{
  gint element_size = table->element_size;
  if (element_size == 1)
    {
      gint8 *indices = (gint8 *) table->indices;
      indices[index] = value;
    }
  else if (element_size == 2)
    {
      gint16 *indices = (gint16 *) table->indices;
      indices[index] = value;
    }
  else if (element_size == 4)
    {
      gint32 *indices = (gint32 *) table->indices;
      indices[index] = value;
    }
  else if (element_size == 8)
    {
      gint64 *indices = (gint64 *) table->indices;
      indices[index] = value;
    }
  else
    {
      g_assert_not_reached();
    }
}

static inline FilterXDictEntry *
_table_get_entries(FilterXDictTable *table)
{
  return (FilterXDictEntry *) ((gchar *) (table + 1) + table->index_size_bytes);
}

static inline FilterXDictEntry *
_table_get_entry(FilterXDictTable *table, FilterXDictEntrySlot index)
{
  FilterXDictEntry *entries = _table_get_entries(table);
  return &entries[index];
}

static inline guint
_table_hash_key(FilterXObject *key)
{
  return filterx_object_hash(key);
}

static inline gboolean
_table_key_equals(FilterXObject *key1, FilterXObject *key2)
{
  return filterx_object_equal(key1, key2);
}

#define PERTURB_SHIFT 5

static gboolean
_table_lookup_index_slot(FilterXDictTable *table, FilterXObject *key, guint hash, FilterXDictIndexSlot *index_slot)
{
  FilterXDictIndexSlot slot = hash & table->mask;
  FilterXDictIndexSlot perturb = hash;
  FilterXDictIndexSlot first_dummy_slot = FILTERX_DICT_INDEX_SLOT_NONE;

  for (guint32 i = 0; i < table->size; i++)
    {
      FilterXDictEntrySlot entry_slot = _table_get_index_entry(table, slot);
      if (entry_slot == FXD_IX_DUMMY && first_dummy_slot == FILTERX_DICT_INDEX_SLOT_NONE)
        {
          /* we should reuse the dummy slot instead of creating a new at the first empty. */
          first_dummy_slot = slot;
        }
      if (entry_slot == FXD_IX_EMPTY)
        {
          /* we found an empty slot, e.g.  we did not find the key but we
           * found where it could be inserted */
          *index_slot = (first_dummy_slot != FILTERX_DICT_INDEX_SLOT_NONE) ? first_dummy_slot : slot;
          return FALSE;
        }
      else if (entry_slot >= 0)
        {
          FilterXDictEntry *entry = _table_get_entry(table, entry_slot);
          if (entry->key == key)
            {
              *index_slot = slot;
              return TRUE;
            }
          if (_table_hash_key(entry->key) == hash)
            {
              /* hash matches, so it's either a hash collision or a match */
              if (_table_key_equals(entry->key, key))
                {
                  /* it's a match! */
                  *index_slot = slot;
                  return TRUE;
                }
              /* hash collision, let's move to the next item */
            }
        }
      perturb >>= PERTURB_SHIFT;
      /* move 5 slots away in a step. We will eventually visit all possible slots. */
      slot = ((5 * slot) + perturb + 1) & table->mask;

    }

  /* worst case scenario: we only find an empty slot linearly, but since we
   * are only filling the hash table 2/3 of its capacity, we have to find an
   * empty slot before the end of the for loop above */

  g_assert_not_reached();
}

/* NOTE: consumes refs of both key/value */
static inline void
_table_insert(FilterXDictTable *table, FilterXObject *key, FilterXObject *value)
{
  guint hash = _table_hash_key(key);

  FilterXDictIndexSlot index_slot;
  FilterXDictEntrySlot entry_slot;
  FilterXDictEntry *entry;

  if (_table_lookup_index_slot(table, key, hash, &index_slot))
    {
      /* found, override old entry */
      entry_slot = _table_get_index_entry(table, index_slot);
      entry = _table_get_entry(table, entry_slot);
      filterx_dict_entry_clear(entry);
    }
  else
    {
      /* not found, create new entry, use the index entry identified by index_slot */
      entry_slot = table->entries_num++;
      entry = _table_get_entry(table, entry_slot);
      _table_set_index_entry(table, index_slot, entry_slot);
    }
  /* entry is not zero initialized, make sure you will all fields */
  entry->key = key;
  entry->value = value;
}

static inline FilterXDictEntrySlot
_table_lookup_entry_slot(FilterXDictTable *table, FilterXObject *key, FilterXDictIndexSlot *index_slot)
{
  guint hash = _table_hash_key(key);
  FilterXDictIndexSlot _index_slot;

  if (!index_slot)
    index_slot = &_index_slot;

  if (!_table_lookup_index_slot(table, key, hash, index_slot))
    return FXD_IX_EMPTY;

  return _table_get_index_entry(table, *index_slot);
}

static inline FilterXDictEntry *
_table_lookup_entry(FilterXDictTable *table, FilterXObject *key, FilterXDictIndexSlot *index_slot)
{
  FilterXDictEntrySlot entry_slot = _table_lookup_entry_slot(table, key, index_slot);
  if (entry_slot < 0)
    return NULL;

  return _table_get_entry(table, entry_slot);
}

static inline gboolean
_table_lookup(FilterXDictTable *table, FilterXObject *key, FilterXObject **value)
{
  FilterXDictEntry *entry = _table_lookup_entry(table, key, NULL);
  if (entry)
    {
      *value = filterx_object_ref(entry->value);
      return TRUE;
    }
  return FALSE;
}

static inline gboolean
_table_isset(FilterXDictTable *table, FilterXObject *key)
{
  guint hash = _table_hash_key(key);

  FilterXDictIndexSlot index_slot;

  if (!_table_lookup_index_slot(table, key, hash, &index_slot))
    return FALSE;

  return TRUE;
}

static inline gboolean
_table_unset(FilterXDictTable *table, FilterXObject *key)
{
  FilterXDictIndexSlot index_slot;
  FilterXDictEntry *entry = _table_lookup_entry(table, key, &index_slot);
  if (!entry)
    return TRUE;

  filterx_dict_entry_clear(entry);
  _table_set_index_entry(table, index_slot, FXD_IX_DUMMY);
  table->entries_empty++;
  return TRUE;
}

/* clear dict entry but return the original value */
static inline FilterXObject *
_table_move(FilterXDictTable *table, FilterXObject *key)
{
  FilterXDictIndexSlot index_slot;
  FilterXDictEntry *entry = _table_lookup_entry(table, key, &index_slot);
  if (!entry)
    return NULL;

  FilterXObject *result = filterx_object_ref(entry->value);
  filterx_dict_entry_clear(entry);
  _table_set_index_entry(table, index_slot, FXD_IX_DUMMY);
  table->entries_empty++;
  return result;
}

static gboolean
_table_foreach(FilterXDictTable *table, FilterXDictForeachFunc func, gpointer user_data)
{
  for (FilterXDictEntrySlot i = 0; i < table->entries_num; i++)
    {
      FilterXDictEntry *entry = _table_get_entry(table, i);

      if (!entry->key)
        continue;

      if (!func(&entry->key, &entry->value, user_data))
        return FALSE;
    }
  return TRUE;
}

static inline gsize
_table_size(FilterXDictTable *table)
{
  return table->entries_num - table->entries_empty;
}

/* the number of bytes a table of @table_size (a power of 2) takes */
static inline gsize
_table_alloc_size(gsize table_size)
{
  return sizeof(FilterXDictTable) +
         table_size * _table_index_element_size(table_size) +
         _table_usable_entries(table_size) * sizeof(FilterXDictEntry);
}

/* initialize an empty table of @table_size (a power of 2), except for its index */
static inline void
_table_init_without_index(FilterXDictTable *table, gsize table_size)
{
  gsize entries_size = _table_usable_entries(table_size);
  gsize element_size = _table_index_element_size(table_size);

  table->size = table_size;
  table->mask = table_size - 1;
  table->entries_size = entries_size;
  table->entries_num = 0;
  table->entries_empty = 0;
  table->element_size = element_size;
  table->index_size_bytes = table_size * element_size;
}

static FilterXDictTable *
_table_new(gsize initial_size)
{
  gint table_size_log2 = round_to_log2(initial_size);
  gsize table_size = pow2(table_size_log2);

  FilterXDictTable *table = g_malloc(_table_alloc_size(table_size));
  _table_init_without_index(table, table_size);

  /* this should set all elements to -1, regardless of element size, at
   * least on computers with 2 complements representation of binary numbers
   * */

  memset(&table->indices, -1, table->index_size_bytes);
  return table;
}

static void
_table_resize_index(FilterXDictTable *target, FilterXDictTable *source)
{
  FilterXDictEntrySlot max = target->entries_num;
  FilterXDictEntry *ep = _table_get_entries(target);
  guint32 mask = target->mask;

  /* iterate over all entries */
  for (FilterXDictEntrySlot entry_slot = 0; entry_slot < max; entry_slot++, ep++)
    {
      if (!ep->key)
        continue;

      guint32 hash = _table_hash_key(ep->key);
      FilterXDictIndexSlot slot = hash & mask;
      FilterXDictIndexSlot perturb = hash;

      /* find index slot */
      while (_table_get_index_entry(target, slot) >= 0)
        {
          perturb >>= PERTURB_SHIFT;
          slot = (slot * 5 + perturb + 1) & mask;
        }
      _table_set_index_entry(target, slot, entry_slot);
    }
}

static void
_table_resize(FilterXDictTable *target, FilterXDictTable *source)
{
  g_assert(target->size >= source->size);

  target->entries_num = source->entries_num;
  target->entries_empty = source->entries_empty;
  memcpy(_table_get_entries(target), _table_get_entries(source), source->entries_size * sizeof(FilterXDictEntry));

  _table_resize_index(target, source);
}

static inline FilterXObject *
_object_clone(FilterXObject *o, gboolean dup)
{
  return dup ? filterx_object_dup(o) : filterx_object_copy(o);
}

static void
_table_clone_index(FilterXDictTable *target, FilterXDictTable *source, FilterXObject *container,
                   FilterXObject *child_of_interest, gboolean dup, gboolean source_is_frozen)
{
  memcpy(&target->indices, &source->indices, target->size * target->element_size);

  /* the keys and values of a frozen dict are frozen too, which are neither copied nor counted */
  if (source_is_frozen && !dup && !child_of_interest)
    return;

  FilterXDictEntrySlot max = target->entries_num;
  FilterXDictEntry *ep = _table_get_entries(target);
  gboolean child_found = FALSE;

  /* iterate over all entries */
  for (FilterXDictEntrySlot entry_slot = 0; entry_slot < max; entry_slot++, ep++)
    {
      if (!ep->key)
        continue;

      ep->key = _object_clone(ep->key, dup);
      if (child_of_interest && filterx_ref_shadows(child_of_interest, ep->value))
        {
          /* child_of_interest is a movable, floating xref, which is grounded by this copy */
          ep->value = _object_clone(child_of_interest, dup);
#if SYSLOG_NG_ENABLE_DEBUG
          g_assert(ep->value == child_of_interest);
#endif
          child_found = TRUE;
        }
      else if (!dup && filterx_object_is_ref(ep->value))
        {
          /* a shared xref has no single parent, and a frozen one must not be written */
          ep->value = filterx_ref_share_child(ep->value);
          continue;
        }
      else
        ep->value = _object_clone(ep->value, dup);
      filterx_ref_set_parent_container(ep->value, container);
    }
  g_assert(child_found || child_of_interest == NULL);
}

static void
_table_clone(FilterXDictTable *target, FilterXDictTable *source, FilterXObject *container,
             FilterXObject *child_of_interest, gboolean dup, gboolean source_is_frozen)
{
  g_assert(target->size == source->size);

  target->entries_num = source->entries_num;
  target->entries_empty = source->entries_empty;
  /* the entries past entries_num are not initialized, see _table_insert() */
  memcpy(_table_get_entries(target), _table_get_entries(source), source->entries_num * sizeof(FilterXDictEntry));

  _table_clone_index(target, source, container, child_of_interest, dup, source_is_frozen);
}

/* @release is FALSE for a table embedded in the dict object */
static inline void
_table_free(FilterXDictTable *table, gboolean free_entries, gboolean release)
{
  if (free_entries)
    {
      for (gsize i = 0; i < table->entries_num; i++)
        {
          FilterXDictEntry *entry = _table_get_entry(table, i);
          filterx_dict_entry_clear(entry);
        }
    }
  if (release)
    g_free(table);
}

typedef struct _FilterXDictObject
{
  FILTERX_MUTABLE_OBJECT_HEADER
  {
    FilterXMapping super;
    FilterXDictTable *table;
  }
  FILTERX_MUTABLE_OBJECT_TAILER;
} FilterXDictObject;

/* a copy allocates its table along with the dict object, see _filterx_dict_clone_container() */
static inline gboolean
_filterx_dict_table_is_embedded(FilterXDictObject *self)
{
  return self->table == (FilterXDictTable *) (self + 1);
}

static inline void
_filterx_dict_free_table(FilterXDictObject *self, gboolean free_entries)
{
  _table_free(self->table, free_entries, !_filterx_dict_table_is_embedded(self));
}

static inline void
_filterx_dict_resize_table_if_needed(FilterXDictObject *self)
{
  FilterXDictTable *old_table = self->table;

  if (old_table->entries_num < old_table->entries_size)
    return;

  FilterXDictTable *new_table = _table_new(old_table->size * 2);
  _table_resize(new_table, old_table);
  _filterx_dict_free_table(self, FALSE);
  self->table = new_table;
}

static gboolean
_filterx_dict_truthy(FilterXObject *s)
{
  return TRUE;
}

static gboolean
_filterx_dict_marshal(FilterXObject *s, GString *repr, LogMessageValueType *t)
{
  *t = LM_VT_JSON;
  return filterx_object_to_json(s, repr);
}

static gboolean
_repr_dict_elem(FilterXObject **key, FilterXObject **value, gpointer user_data)
{
  gpointer *args = (gpointer *) user_data;
  GString *repr = (GString *) args[0];
  gboolean *first = (gboolean *) args[1];

  if (!(*first))
    g_string_append_c(repr, ',');
  else
    *first = FALSE;

  if (!filterx_object_repr_append(*key, repr))
    return FALSE;
  g_string_append_c(repr, ':');

  return filterx_object_repr_append(*value, repr);
}

static gboolean
_filterx_dict_repr(FilterXObject *s, GString *repr)
{
  FilterXDictObject *self = (FilterXDictObject *) s;
  gboolean first = TRUE;
  gpointer args[] = { repr, &first };

  g_string_append_c(repr, '{');

  if (self->table)
    {
      if (!_table_foreach(self->table, _repr_dict_elem, args))
        return FALSE;
    }

  g_string_append_c(repr, '}');
  return TRUE;
}

static FilterXObject *
_filterx_dict_get_subscript(FilterXObject *s, FilterXObject *key)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  const gchar *error = NULL;
  if (!filterx_mapping_normalize_key(key, &error))
    {
      filterx_eval_push_error(error, key);
      return NULL;
    }

  if (!self->table)
    return NULL;

  FilterXObject *value = NULL;
  if (!_table_lookup(self->table, key, &value))
    return NULL;
  return value;
}

static gboolean
_filterx_dict_set_subscript(FilterXObject *s, FilterXObject *key, FilterXObject **new_value)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  const gchar *error = NULL;
  if (!filterx_mapping_normalize_key(key, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  if (!self->table)
    self->table = _table_new(FILTERX_DICT_MIN_SIZE);

  _filterx_dict_resize_table_if_needed(self);

  /* the key is ours to keep just like the value, the same rule applies */
  FilterXObject *stored_key = filterx_object_ref_as_child(key);
  filterx_object_assert_child_storable(s, stored_key);
  _table_insert(self->table, stored_key, filterx_object_cow_store_child(s, new_value));

  return TRUE;
}

static gboolean
_filterx_dict_is_key_set(FilterXObject *s, FilterXObject *key)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  const gchar *error = NULL;
  if (!filterx_mapping_normalize_key(key, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  if (!self->table)
    return FALSE;

  return _table_isset(self->table, key);
}

static FilterXObject *
_filterx_dict_is_member_of(FilterXObject *s, FilterXObject *member)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  const gchar *error = NULL;
  if (!filterx_mapping_normalize_key(member, &error))
    {
      filterx_eval_push_error(error, member);
      return FALSE;
    }

  if (!self->table)
    return filterx_boolean_new(FALSE);

  return filterx_boolean_new(_table_isset(self->table, member));
}

static gboolean
_filterx_dict_unset_key(FilterXObject *s, FilterXObject *key)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  const gchar *error = NULL;
  if (!filterx_mapping_normalize_key(key, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  if (!self->table)
    return TRUE;

  return _table_unset(self->table, key);
}

static FilterXObject *
_filterx_dict_move_key(FilterXObject *s, FilterXObject *key)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  const gchar *error = NULL;
  if (!filterx_mapping_normalize_key(key, &error))
    {
      filterx_eval_push_error(error, key);
      return FALSE;
    }

  if (!self->table)
    return NULL;

  FilterXObject *value = _table_move(self->table, key);
  if (!value)
    return NULL;

  return filterx_ref_float(filterx_ref_unshare_child(value));
}

static FilterXObject *
_filterx_dict_own_child(FilterXObject *s, FilterXObject *container, FilterXObject *key)
{
  FilterXDictObject *self = (FilterXDictObject *) s;
  FilterXDictEntry *entry = _table_lookup_entry(self->table, key, NULL);

  filterx_ref_own_child(&entry->value, container);
  return filterx_object_ref(entry->value);
}

static gboolean
_own_dict_item(FilterXObject **key, FilterXObject **value, gpointer user_data)
{
  filterx_ref_own_child(value, (FilterXObject *) user_data);
  return TRUE;
}

static void
_filterx_dict_own_children(FilterXObject *s, FilterXObject *container)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  if (self->table)
    _table_foreach(self->table, _own_dict_item, container);
}

static gboolean
_filterx_dict_len(FilterXObject *s, guint64 *len)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  if (self->table)
    {
      *len = _table_size(self->table);
      return TRUE;
    }
  *len = 0;
  return TRUE;
}

static gboolean
_filterx_dict_foreach_inner(FilterXObject **key, FilterXObject **value, gpointer user_data)
{
  gpointer *args = (gpointer *) user_data;
  FilterXObjectIterFunc func = args[0];
  gpointer func_data = args[1];

  return func(*key, *value, func_data);
}

static gboolean
_filterx_dict_iter(FilterXObject *s, FilterXObjectIterFunc func, gpointer user_data)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  if (!self->table)
    return TRUE;
  gpointer args[] = { func, user_data };
  return _table_foreach(self->table, _filterx_dict_foreach_inner, args);
}

static FilterXObject *
_filterx_dict_new_bare_with_table(FilterXDictTable *table)
{
  FilterXDictObject *self = filterx_new_object(FilterXDictObject);

  filterx_mapping_init_instance(&self->super, &FILTERX_TYPE_NAME(dict));
  self->table = table;
  return &self->super.super;
}

static FilterXObject *
_filterx_dict_clone_container(FilterXObject *s, FilterXObject *container, FilterXObject *child_of_interest,
                              gboolean dup)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  if (!self->table)
    return _filterx_dict_new_bare_with_table(NULL);

  gsize table_size = self->table->size;
  gsize table_alloc_size = _table_alloc_size(table_size);

  /* too large for one allocation: the dict comes from the allocator, its table from the heap */
  if (!filterx_eval_alloc_size_supported(sizeof(FilterXDictObject) + table_alloc_size))
    {
      FilterXDictTable *table = _table_new(table_size);
      _table_clone(table, self->table, container, child_of_interest, dup, filterx_object_is_preserved(s));
      return _filterx_dict_new_bare_with_table(table);
    }

  /* one allocation for the dict and its table */
  FilterXDictObject *clone = filterx_new_object_with_extra(FilterXDictObject, table_alloc_size);
  filterx_mapping_init_instance(&clone->super, &FILTERX_TYPE_NAME(dict));
  clone->table = (FilterXDictTable *) (clone + 1);
  _table_init_without_index(clone->table, table_size);

  _table_clone(clone->table, self->table, container, child_of_interest, dup, filterx_object_is_preserved(s));
  return &clone->super.super;
}

static FilterXObject *
_filterx_dict_clone(FilterXObject *s)
{
  return _filterx_dict_clone_container(s, NULL, NULL, FALSE);
}

static gboolean
_dedup_dict_item(FilterXObject **key, FilterXObject **value, gpointer user_data)
{
  FilterXObjectDeduplicator *dedup = (FilterXObjectDeduplicator *) user_data;

  filterx_object_dedup(key, dedup);
  filterx_object_dedup(value, dedup);
  return TRUE;
}

static void
_filterx_dict_dedup(FilterXObject **pself, FilterXObjectDeduplicator *freezer)
{
  FilterXDictObject *self = (FilterXDictObject *) *pself;

  if (!self->table)
    return;

  g_assert(_table_foreach(self->table, _dedup_dict_item, freezer));
}

static gboolean
_freeze_dict_item(FilterXObject **key, FilterXObject **value, gpointer user_data)
{
  FilterXObjectFreezer *freezer = (FilterXObjectFreezer *) user_data;

  filterx_object_freeze(*key, freezer);
  filterx_object_freeze(*value, freezer);
  return TRUE;
}

static void
_filterx_dict_freeze(FilterXObject *s, FilterXObjectFreezer *freezer)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  filterx_object_freezer_keep(freezer, s);

  if (!self->table)
    return;

  g_assert(_table_foreach(self->table, _freeze_dict_item, freezer));
}

FilterXDictAnchor
filterx_dict_get_anchor_for_key(FilterXObject *s, FilterXObject *key)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  FilterXDictAnchor anchor = (FilterXDictAnchor) _table_lookup_entry_slot(self->table, key, NULL);
  g_assert(anchor >= 0);
  return anchor;
}

void
filterx_dict_set_subscript_by_anchor(FilterXObject *s, FilterXDictAnchor anchor, FilterXObject **new_value)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  FilterXDictEntry *entry = _table_get_entry(self->table, (FilterXDictEntrySlot) anchor);
  filterx_ref_unset_parent_container(entry->value);
  filterx_object_unref(entry->value);

  entry->value = filterx_object_cow_store_child(s, new_value);
}

FilterXObject *
filterx_dict_new_bare(void)
{
  return _filterx_dict_new_bare_with_table(NULL);
}

FilterXObject *
filterx_dict_new(void)
{
  FilterXObject *self = filterx_dict_new_bare();
  filterx_object_cow_prepare(&self);
  return self;
}

FilterXObject *
filterx_dict_sized_new_bare(gsize init_size)
{
  if (init_size == 0)
    return filterx_dict_new_bare();

  if (init_size < FILTERX_DICT_MIN_SIZE)
    init_size = FILTERX_DICT_MIN_SIZE;
  init_size = init_size * 3 / 2;

  return _filterx_dict_new_bare_with_table(_table_new(init_size));
}

FilterXObject *
filterx_dict_sized_new(gsize init_size)
{
  FilterXObject *self = filterx_dict_sized_new_bare(init_size);
  filterx_object_cow_prepare(&self);
  return self;
}

static void
_filterx_dict_free(FilterXObject *s)
{
  FilterXDictObject *self = (FilterXDictObject *) s;

  if (self->table)
    _filterx_dict_free_table(self, TRUE);
  filterx_object_free_method(s);
}

FilterXObject *
filterx_dict_new_from_args(FilterXExpr *s, FilterXObject *args[], gsize args_len)
{
  if (args_len == 0)
    return filterx_dict_new();

  if (args_len != 1)
    {
      filterx_eval_push_error("Too many arguments", NULL);
      return NULL;
    }

  FilterXObject *arg = args[0];

  FilterXObject *arg_unwrapped = filterx_ref_unwrap_ro(arg);
  if (filterx_object_is_type(arg_unwrapped, &FILTERX_TYPE_NAME(dict)))
    return filterx_object_vref(arg);

  if (filterx_object_is_type(arg_unwrapped, &FILTERX_TYPE_NAME(mapping)))
    {
      FilterXObject *self = filterx_dict_new();
      if (!filterx_mapping_merge(self, arg_unwrapped))
        {
          filterx_object_vunref(self);
          return NULL;
        }
      return self;
    }

  const gchar *repr;
  gsize repr_len;
  repr = filterx_string_get_value_ref(arg, &repr_len);
  if (repr)
    {
      GError *error = NULL;
      FilterXObject *self = filterx_object_from_json(repr, repr_len, &error);
      if (!self)
        {
          filterx_eval_push_error_info_printf("Failed to create dict",
                                              "Argument must be a valid JSON string: %s",
                                              error->message);
          g_clear_error(&error);
          return NULL;
        }
      if (!filterx_object_is_type_or_ref(self, &FILTERX_TYPE_NAME(mapping)))
        {
          filterx_object_vunref(self);
          return NULL;
        }
      return self;
    }

  filterx_eval_push_error_info_printf("Failed to create dict",
                                      "Argument must be a dict or a string, got: %s",
                                      filterx_object_get_type_name(arg));
  return NULL;
}

FILTERX_DEFINE_TYPE(dict, FILTERX_TYPE_NAME(mapping),
                    .is_mutable = TRUE,
                    .truthy = _filterx_dict_truthy,
                    .free_fn = _filterx_dict_free,
                    .marshal = _filterx_dict_marshal,
                    .repr = _filterx_dict_repr,
                    .clone = _filterx_dict_clone,
                    .clone_container = _filterx_dict_clone_container,
                    .own_child = _filterx_dict_own_child,
                    .own_children = _filterx_dict_own_children,
                    .get_subscript = _filterx_dict_get_subscript,
                    .set_subscript = _filterx_dict_set_subscript,
                    .is_key_set = _filterx_dict_is_key_set,
                    .is_member_of = _filterx_dict_is_member_of,
                    .unset_key = _filterx_dict_unset_key,
                    .move_key = _filterx_dict_move_key,
                    .iter = _filterx_dict_iter,
                    .len = _filterx_dict_len,
                    .freeze = _filterx_dict_freeze,
                    .dedup = _filterx_dict_dedup,
                   );
