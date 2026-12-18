/*
 * Copyright (c) 2025 Axoflow
 * Copyright (c) 2025 Balazs Scheidler <balazs.scheidler@axoflow.com>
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

#ifndef FILTERX_OBJECT_LIST_H
#define FILTERX_OBJECT_LIST_H

#include "filterx/filterx-sequence.h"

typedef struct _FilterXListObject
{
  FILTERX_MUTABLE_OBJECT_HEADER
  {
    FilterXSequence super;
    GPtrArray *array;
  }
  FILTERX_MUTABLE_OBJECT_TAILER;
} FilterXListObject;

G_STATIC_ASSERT(sizeof(FilterXListObject) == sizeof(FilterXMutableObject));

FILTERX_DECLARE_TYPE(list);

/* the object without its xref wrapper, only for code that needs the concrete type */
FilterXObject *filterx_list_new_bare(void);
FilterXObject *filterx_list_new(void);
FilterXObject *filterx_list_new_from_syslog_ng_list(const gchar *repr, gssize repr_len);
FilterXObject *filterx_list_new_from_args(FilterXExpr *s, FilterXObject *args[], gsize args_len);

/* Unwraps a FilterXRef and calls the list's get_subscript directly, without the vtable. */
FilterXObject *filterx_list_get_subscript(FilterXObject *s, FilterXObject *key);

/* Calls the list's set_subscript directly, without the vtable, and keeps the FilterXRef
 * cow and parent linkage. */
gboolean filterx_list_set_subscript_by_key(FilterXObject *s, FilterXObject *key, FilterXObject **new_value);


/* these are low-level, fast interfaces which bypass a lot of validations */

/* NOTE: index must be valid! */
static inline FilterXObject *
filterx_list_peek_subscript(FilterXObject *s, gint64 index)
{
  FilterXListObject *self = (FilterXListObject *) s;
  return (FilterXObject *) g_ptr_array_index(self->array, index);
}

/* NOTE: index must be valid! */
static inline void
filterx_list_set_subscript(FilterXObject *s, gint64 index, FilterXObject **new_value)
{
  FilterXListObject *self = (FilterXListObject *) s;

  FilterXObject **slot = (FilterXObject **) &g_ptr_array_index(self->array, index);
  filterx_ref_unset_parent_container(*slot);
  filterx_object_unref(*slot);
  *slot = filterx_object_cow_store_child(s, new_value);
}


#endif
