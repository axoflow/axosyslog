/*
 * Copyright (c) 2026 László Várady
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

#ifndef FILTERX_SCOPE_VAR_LAYOUT_H
#define FILTERX_SCOPE_VAR_LAYOUT_H

#include "filterx/filterx-expr.h"
#include "filterx/filterx-variable.h"

typedef struct _FilterXScopeVariableLayout
{
  FilterXVariableHandle *handles;
  guint32 num_variables;
  guint64 handle_bloom_filter;
} FilterXScopeVariableLayout;

FilterXScopeVariableLayout *filterx_scope_variable_layout_new(FilterXExpr *root);
FilterXScopeVariableLayout *filterx_scope_variable_layout_new_from_handles(FilterXVariableHandle *handles, gsize size);
void filterx_scope_variable_layout_free(FilterXScopeVariableLayout *self);

static inline guint64
filterx_scope_variable_layout_bloom_bit(FilterXVariableHandle handle)
{
  return G_GUINT64_CONSTANT(1) << (handle % 64);
}

/* the index of @handle in @self, -1 if it has none; inline, as the scope
 * looks a variable up in the layout of every ancestor it walks */
static inline gint
filterx_scope_variable_layout_get_index(FilterXScopeVariableLayout *self, FilterXVariableHandle handle)
{
  if (!(self->handle_bloom_filter & filterx_scope_variable_layout_bloom_bit(handle)))
    return -1;

  gint l = 0, h = (gint) self->num_variables - 1;

  while (l <= h)
    {
      gint m = (l + h) >> 1;
      FilterXVariableHandle mv = self->handles[m];

      if (mv == handle)
        return m;
      else if (mv > handle)
        h = m - 1;
      else
        l = m + 1;
    }

  return -1;
}

#endif
