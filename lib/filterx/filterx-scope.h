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
#ifndef FILTERX_SCOPE_H_INCLUDED
#define FILTERX_SCOPE_H_INCLUDED

#include "filterx-object.h"
#include "filterx-variable.h"
#include "filterx/filterx-scope-var-layout.h"
#include "logmsg/logmsg.h"

/*
 * FilterXScope represents variables in a filterx scope.
 *
 * Variables are either tied to a LogMessage (when we are caching
 * demarshalled values in the scope) or are values that are "floating", e.g.
 * not yet tied to any values in the underlying LogMessage.
 *
 * Floating values are "temp" values that are not synced to the LogMessage
 * upon the exit from the scope.
 *
 */

typedef struct _FilterXScope FilterXScope;
struct _FilterXScope
{
  /* owns_parent_and_layout: a filterx_scope_dup() result, which owns its
   * parent scope and its layout, freed along with it
   *
   * owns_msg: we hold a reference to @msg; a new scope borrows the message
   * of its parent, which outlives it and does not change while it exists */
  guint16 fork_point:1, dirty:1, syncable:1, owns_parent_and_layout:1, owns_msg:1;
  FilterXGenCounter generation;
  LogMessage *msg;
  FilterXScope *parent_scope;
  /* the nearest ancestor worth visiting when looking up a variable */
  FilterXScope *lookup_parent;

  FilterXScopeVariableLayout *layout;
  /* the number of variables we own: not the borrowed ones, and not those
   * that were moved to a descendant */
  guint32 variables_used;
  guint32 variables_size;
  FilterXVariable variables[0];
};

typedef gboolean (*FilterXScopeForeachFunc)(FilterXVariable *variable, gpointer user_data);

/* Used by filterx_scope_dup() to detach a variable's value from anything
 * that would not survive the duplication (e.g.  a thread specific
 * allocator, or config reload).  Must return an independent, owned
 * reference. */
typedef FilterXObject *(*FilterXScopeValueSnapshotFunc)(FilterXObject *value);

void filterx_scope_sync(FilterXScope *self, LogMessage **pmsg, const LogPathOptions *path_options);

FilterXVariable *filterx_scope_pull_variable_from_parents(FilterXScope *self, FilterXVariableHandle handle,
                                                          FilterXVariable *output, gboolean for_overwrite);
void filterx_scope_pull_variable_from_message(FilterXScope *self, FilterXVariable *v);
void filterx_scope_take_borrowed_variable(FilterXScope *self, FilterXVariable *variable);

/* variables and their objects must not be modified */
gboolean filterx_scope_foreach_variable_readonly(FilterXScope *self, FilterXScopeForeachFunc func, gpointer user_data);

gsize filterx_scope_get_alloc_size(FilterXScopeVariableLayout *layout);
void filterx_scope_init_instance(FilterXScope *storage, gsize storage_size, FilterXScope *parent_scope,
                                 FilterXScopeVariableLayout *layout);
void filterx_scope_clear(FilterXScope *self);
FilterXScope *filterx_scope_new(FilterXScope *parent_scope, FilterXScopeVariableLayout *layout);
void filterx_scope_free(FilterXScope *self);

/* Duplicates @self into an independent copy that is safe to keep around
 * (and hand to another thread) past the lifetime of @self, e.g. to resume
 * evaluation later. The result is @self's own variables under @self's own
 * layout (so every scope_var_idx the compiler assigned against @self
 * stays valid), optionally parented onto a second scope holding a
 * flattened snapshot of the declared floating variables visible through
 * @self's ancestor chain (plain floating variables don't survive a scope
 * boundary by design, see filterx_variable_is_declared()).
 * @self has to be synced to the message first (filterx_scope_sync()):
 * message-tied variables are left out altogether, the copy holds a
 * copy-on-write clone of the message as it is at this point and pulls them
 * from there on demand.  Every value is copied with @snapshot_value.
 * Each scope in the returned chain owns its parent scope and its own
 * FilterXScopeVariableLayout, filterx_scope_free() releases them too. */
FilterXScope *filterx_scope_dup(FilterXScope *self, FilterXScopeValueSnapshotFunc snapshot_value);

static inline void
filterx_scope_set_dirty(FilterXScope *self)
{
  self->dirty = TRUE;
}

static inline gboolean
filterx_scope_is_dirty(FilterXScope *self)
{
  return self->dirty;
}

static inline FilterXVariable *
filterx_scope_register_variable(FilterXScope *self, FilterXVariableType variable_type, FilterXVariableHandle handle,
                                gint scope_var_idx)
{
#if SYSLOG_NG_ENABLE_DEBUG
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);
#endif

  FilterXVariable *v = &self->variables[scope_var_idx];

  /* a stale variable of ours that is registered again is counted already */
  if (!v->variable_type || v->borrowed)
    self->variables_used++;
  filterx_variable_init_instance(v, variable_type, handle);

  if (variable_type == FX_VAR_MESSAGE_TIED)
    filterx_scope_pull_variable_from_message(self, v);
  else
    filterx_variable_set_value(v, NULL, FALSE, self->generation);
  return v;
}

static inline FilterXObject *
filterx_scope_get_variable(FilterXScope *self, FilterXVariable *v)
{
  return filterx_variable_get_value(v);
}

static inline void
filterx_scope_set_variable(FilterXScope *self, FilterXVariable *v, FilterXObject **value, gboolean assignment)
{
  if (G_UNLIKELY(v->borrowed))
    filterx_scope_take_borrowed_variable(self, v);

  if (filterx_variable_is_floating(v))
    {
      G_STATIC_ASSERT(sizeof(v->generation) == sizeof(self->generation));
      filterx_variable_set_value(v, value, assignment, self->generation);
    }
  else
    {
      G_STATIC_ASSERT(sizeof(v->generation) == sizeof(self->msg->generation));
      filterx_variable_set_value(v, value, assignment, self->msg->generation);
    }
}

static inline void
filterx_scope_unset_variable(FilterXScope *self, FilterXVariable *v)
{
  if (G_UNLIKELY(v->borrowed))
    filterx_scope_take_borrowed_variable(self, v);

  if (filterx_variable_is_floating(v))
    filterx_variable_unset_value(v, self->generation);
  else
    filterx_variable_unset_value(v, self->msg->generation);
}

/* @self takes a reference to @msg, even if this is the message it has
 * borrowed from its parent so far */
static inline void
filterx_scope_set_message(FilterXScope *self, LogMessage *msg)
{
  if (msg == self->msg && self->owns_msg)
    return;
  if (self->msg && self->owns_msg)
    log_msg_unref(self->msg);
  self->msg = log_msg_ref(msg);
  self->owns_msg = TRUE;
}

/* @self works on @msg from now on.  This is usually the message it has
 * already, borrowed from its parent, which stays as it is: a reference is
 * only taken for a different message. */
static inline void
filterx_scope_update_message(FilterXScope *self, LogMessage *msg)
{
  if (msg != self->msg)
    filterx_scope_set_message(self, msg);
}

static inline void
filterx_scope_mark_fork_point(FilterXScope *self)
{
  self->fork_point = TRUE;
}

static inline gboolean
filterx_scope_is_fork_point(FilterXScope *self)
{
  return self->fork_point;
}

/* a variable of a past generation (an earlier message) is stale, unless it is declared */
static inline gboolean
filterx_scope_validate_variable(FilterXScope *self, FilterXVariable *variable)
{
  if (filterx_variable_is_declared(variable))
    return TRUE;

  if (filterx_variable_is_floating(variable) &&
      !filterx_variable_is_same_generation(variable, self->generation))
    return FALSE;

  if (filterx_variable_is_message_tied(variable) &&
      !filterx_variable_is_same_generation(variable, self->msg->generation))
    return FALSE;
  return TRUE;
}

static inline FilterXVariable *
_filterx_scope_lookup_variable(FilterXScope *self, FilterXVariableHandle handle, gint scope_var_idx,
                               gboolean for_overwrite)
{
#if SYSLOG_NG_ENABLE_DEBUG
  /* the index comes from the layout the scope was allocated with */
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);
#endif

  FilterXVariable *v = &self->variables[scope_var_idx];

  if (G_UNLIKELY(!v->variable_type))
    return filterx_scope_pull_variable_from_parents(self, handle, v, for_overwrite);

  if (filterx_scope_validate_variable(self, v))
    return v;

  return NULL;
}

/*
 * The variable of @handle in the slot @scope_var_idx of @self.  An empty
 * slot is filled from the nearest parent scope that has the variable, see
 * filterx_scope_pull_variable_from_parents().  NULL if the variable is not
 * set, or its value is stale.
 */
static inline FilterXVariable *
filterx_scope_lookup_variable(FilterXScope *self, FilterXVariableHandle handle, gint scope_var_idx)
{
  return _filterx_scope_lookup_variable(self, handle, scope_var_idx, FALSE);
}

/*
 * Like filterx_scope_lookup_variable(), for a caller that overwrites the
 * value right away: a variable pulled across a fork point keeps its type, but
 * its value is not copied.
 */
static inline FilterXVariable *
filterx_scope_lookup_variable_for_overwrite(FilterXScope *self, FilterXVariableHandle handle, gint scope_var_idx)
{
  return _filterx_scope_lookup_variable(self, handle, scope_var_idx, TRUE);
}

/* like filterx_scope_lookup_variable(), without pulling the variable from a parent scope */
static inline FilterXVariable *
filterx_scope_lookup_own_variable(FilterXScope *self, gint scope_var_idx)
{
#if SYSLOG_NG_ENABLE_DEBUG
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);
#endif

  FilterXVariable *v = &self->variables[scope_var_idx];

  if (!v->variable_type || !filterx_scope_validate_variable(self, v))
    return NULL;

  return v;
}

#endif
