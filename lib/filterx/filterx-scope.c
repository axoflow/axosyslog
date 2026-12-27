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
#include "filterx/filterx-scope.h"
#include "filterx/object-message-value.h"
#include "filterx/object-string.h"
#include "filterx/object-null.h"
#include "scratch-buffers.h"
#include "logpipe.h"

typedef enum _FilterXVariablePullMode
{
  FX_VAR_PULL_COPY,
  FX_VAR_PULL_MOVE,
  /* share the variable of the parent without a reference of our own: the
   * scope of a read-only block, which never changes it, and the parent
   * outlives the evaluation of the block */
  FX_VAR_PULL_BORROW,
} FilterXVariablePullMode;

/* the variable of @handle in @self, NULL unless its slot is in use */
static inline FilterXVariable *
_get_variable_in_use(FilterXScope *self, FilterXVariableHandle handle)
{
  /* cheap rejects before the binary search: most ancestors on a long path
   * hold nothing, or nothing in the handle range of their layout */
  if (!self->variables_used)
    return NULL;
  FilterXScopeVariableLayout *layout = self->layout;
  if (handle < layout->handles[0] || handle > layout->handles[layout->num_variables - 1])
    return NULL;

  gint idx = filterx_scope_variable_layout_get_index(layout, handle);

  /* a borrowed variable is owned by a parent scope, it is found there */
  if (idx < 0 || !self->variables[idx].variable_type || self->variables[idx].borrowed)
    return NULL;
  return &self->variables[idx];
}

static inline gboolean
_validate_variable(FilterXScope *self, FilterXVariable *variable)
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

/* @parent_variable is of @parent_scope, an ancestor of @self */
static FilterXVariable *
_pull_variable_from_parent_scope(FilterXScope *self, FilterXVariablePullMode pull_mode,
                                 FilterXScope *parent_scope, FilterXVariable *parent_variable,
                                 FilterXVariable *output)
{
  *output = *parent_variable;
  if (pull_mode == FX_VAR_PULL_BORROW)
    {
      output->borrowed = TRUE;
      return output;
    }

  self->variables_used++;
  if (output->value)
    {
      if (pull_mode == FX_VAR_PULL_COPY)
        output->value = filterx_object_copy(output->value);
      else if (pull_mode == FX_VAR_PULL_MOVE)
        {
          /* move variable without creating refs/copies from a scope that won't be ever used */
          parent_variable->value = NULL;
        }
    }

  if (pull_mode == FX_VAR_PULL_MOVE)
    {
      parent_variable->variable_type = FX_VAR_NONE;
      parent_scope->variables_used--;
    }

  msg_trace("Filterx scope, pulling scope variable",
            evt_tag_str("variable", log_msg_get_value_name((filterx_variable_get_nv_handle(output)), NULL)));
  return output;
}

static inline FilterXVariable *
_search_and_pull_from_parent_scopes(FilterXScope *self, FilterXVariableHandle handle, FilterXVariable *output)
{
  gboolean crossed_fork_point = FALSE;

  for (FilterXScope *scope = self->lookup_parent; scope; scope = scope->lookup_parent)
    {
      if (filterx_scope_is_fork_point(scope))
        crossed_fork_point = TRUE;

      FilterXVariable *v = _get_variable_in_use(scope, handle);
      if (v)
        {
          /* NOTE: we validate against @self */
          if (_validate_variable(self, v))
            {
              FilterXVariablePullMode pull_mode = crossed_fork_point ? FX_VAR_PULL_COPY : FX_VAR_PULL_MOVE;
              if (self->layout && self->layout->read_only)
                pull_mode = FX_VAR_PULL_BORROW;
              return _pull_variable_from_parent_scope(self, pull_mode, scope, v, output);
            }
          else
            msg_trace("Filterx scope, not pulling stale scope variable",
                      evt_tag_str("variable", log_msg_get_value_name((filterx_variable_get_nv_handle(v)), NULL)));

          return NULL;
        }
    }

  return NULL;
}

/* @variable of @self is borrowed and is about to be set.  This happens in a
 * read-only block too: reading a message value stores its unmarshalled form
 * in the variable, see filterx_expr_make_typed_object().
 *
 * Pull the variable from its owner first, the way a block that writes does:
 * moved, or copied across a fork point.  The owner must not keep it on an
 * unforked path: filterx_scope_sync() writes the variables of the parent
 * scopes after ours, so the value the owner has would be the one that ends up
 * in the message. */
void
filterx_scope_take_borrowed_variable(FilterXScope *self, FilterXVariable *variable)
{
  gboolean crossed_fork_point = FALSE;

  g_assert(variable->borrowed);
  for (FilterXScope *scope = self->lookup_parent; scope; scope = scope->lookup_parent)
    {
      if (filterx_scope_is_fork_point(scope))
        crossed_fork_point = TRUE;

      FilterXVariable *v = _get_variable_in_use(scope, variable->handle);
      if (v)
        {
          FilterXVariablePullMode pull_mode = crossed_fork_point ? FX_VAR_PULL_COPY : FX_VAR_PULL_MOVE;
          _pull_variable_from_parent_scope(self, pull_mode, scope, v, variable);
          return;
        }
    }

  /* the owner outlives the borrower and nothing else could take the variable from it */
  g_assert_not_reached();
}

FilterXVariable *
filterx_scope_lookup_variable(FilterXScope *self, FilterXVariableHandle handle, gint scope_var_idx)
{
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);

  FilterXVariable *v = &self->variables[scope_var_idx];

  if (G_UNLIKELY(!v->variable_type))
    return _search_and_pull_from_parent_scopes(self, handle, v);

  if (_validate_variable(self, v))
    return v;

  return NULL;
}

static FilterXObject *
_pull_variable_from_message(FilterXScope *self, NVHandle handle)
{
  return filterx_extract_object_from_logmsg(self->msg, handle);
}

FilterXVariable *
filterx_scope_register_variable(FilterXScope *self, FilterXVariableType variable_type, FilterXVariableHandle handle,
                                gint scope_var_idx)
{
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);

  FilterXVariable *v = &self->variables[scope_var_idx];

  /* a stale variable of ours that is registered again is counted already */
  if (!v->variable_type || v->borrowed)
    self->variables_used++;
  filterx_variable_init_instance(v, variable_type, handle);

  /* the scope needs to be synced with the message if it holds a
   * message-tied variable (e.g.  $MSG) */
  if (variable_type == FX_VAR_MESSAGE_TIED)
    {
      FilterXObject *value = _pull_variable_from_message(self, filterx_variable_handle_to_nv_handle(handle));
      self->syncable = TRUE;

      /* NOTE: value may be NULL on an error, in that case the variable becomes an unset one */
      filterx_variable_set_value(v, &value, FALSE, self->msg->generation);
      filterx_object_unref(value);
    }
  else
    {
      filterx_variable_set_value(v, NULL, FALSE, self->generation);
    }
  return v;
}

gboolean
filterx_scope_foreach_variable_readonly(FilterXScope *self, FilterXScopeForeachFunc func, gpointer user_data)
{
  gboolean result = TRUE;
  GHashTable *already_found = g_hash_table_new(g_direct_hash, g_direct_equal);

  for (FilterXScope *scope = self; scope; scope = scope->parent_scope)
    {
      for (guint32 i = 0; i < scope->variables_size; i++)
        {
          FilterXVariable *variable = &scope->variables[i];

          /* a borrowed variable is listed from the scope that owns it */
          if (!variable->variable_type || variable->borrowed)
            continue;

          /* the nearest scope wins, like in a lookup, even if the variable is unset or stale there */
          if (!g_hash_table_add(already_found, GSIZE_TO_POINTER(variable->handle)))
            continue;

          /* NOTE: we validate against @self */
          if (!variable->value || !_validate_variable(self, variable))
            continue;

          /* objects are not pulled into the current scope (not cloned), so this is a readonly view */
          if (!func(variable, user_data))
            {
              result = FALSE;
              goto exit;
            }
        }
    }

exit:
  g_hash_table_destroy(already_found);
  return result;
}

static void
_filterx_scope_make_object_direct(FilterXObject **object)
{
  if (!(*object) || !filterx_object_is_nvtable_backed(*object))
    return;

  FilterXObject *direct = filterx_object_dup(*object);
  filterx_object_unref(*object);
  *object = direct;
}

static void
_filterx_scope_make_nvtable_backed_variables_direct(FilterXScope *self)
{
  for (FilterXScope *scope = self;
       scope && filterx_scope_is_dirty(scope) && !filterx_scope_is_fork_point(scope);
       scope = scope->parent_scope)
    {
      if (!scope->variables_used)
        continue;

      for (guint32 i = 0; i < scope->variables_size; i++)
        {
          FilterXVariable *v = &scope->variables[i];
          if (!v->variable_type || v->borrowed)
            continue;

          if (filterx_variable_is_message_tied(v) || filterx_variable_is_declared(v))
            _filterx_scope_make_object_direct(&v->value);
        }
    }
}

/*
 * 1) sync objects to message
 * 2) drop undeclared objects
 */
void
filterx_scope_sync(FilterXScope *self, LogMessage **pmsg, const LogPathOptions *path_options)
{
  filterx_scope_update_message(self, *pmsg);
  if (!self->dirty)
    {
      msg_trace("Filterx sync: not syncing as scope is not dirty",
                evt_tag_printf("scope", "%p", self));
      return;
    }
  if (!self->syncable)
    {
      msg_trace("Filterx sync: not syncing as there are no variables to sync",
                evt_tag_printf("scope", "%p", self));
      self->dirty = FALSE;
      return;
    }

  /*
   * This has to run before the sync below writes anything back to the message:
   * a write may overwrite the NVTable entry that a later, not-yet-duplicated
   * variable still points into.
   */
  _filterx_scope_make_nvtable_backed_variables_direct(self);

  GString *buffer = NULL;

  gint msg_generation = self->msg->generation;

  for (FilterXScope *scope = self;
       scope && filterx_scope_is_dirty(scope) && !filterx_scope_is_fork_point(scope);
       scope = scope->parent_scope)
    {
      /* Floating variables are not synced, and they are in the slots after the
       * message-tied ones.
       *
       * we could unset undeclared, floating values here as we are
       * transitioning to the next filterx block.  But this is also
       * addressed by the variable generation counter mechanism.  This
       * means that we will unset those if some expr actually refers to
       * it.  Also, we skip the entire sync exercise, unless we have
       * message tied values, so we need to work even if floating
       * variables are not synced.
       *
       * With that said, let's not clear these.
       */
      guint32 num_message_tied = scope->variables_used ? scope->layout->num_message_tied : 0;
      for (guint32 i = 0; i < num_message_tied; i++)
        {
          FilterXVariable *v = &scope->variables[i];
          if (!v->variable_type || v->borrowed)
            continue;

          /* we don't need to sync the value if it was extracted from the
           * message but was not changed in place (for mutable objects), and
           * was not assigned to. */
          if (v->value == NULL)
            {
              if (log_msg_is_value_set(self->msg, filterx_variable_get_nv_handle(v)))
                {
                  filterx_scope_update_message(self, log_msg_make_writable(pmsg, path_options));
                  g_assert(v->generation == msg_generation);

                  msg_trace("Filterx sync: whiteout variable, unsetting in message",
                            evt_tag_str("variable", log_msg_get_value_name(filterx_variable_get_nv_handle(v), NULL)));
                  log_msg_unset_value(self->msg, filterx_variable_get_nv_handle(v));
                }

              filterx_variable_unassign(v);
              v->generation++;
            }
          else if (filterx_variable_is_assigned(v) || filterx_object_is_dirty(v->value))
            {
              LogMessageValueType t;

              if (!buffer)
                buffer = scratch_buffers_alloc();

              filterx_scope_update_message(self, log_msg_make_writable(pmsg, path_options));
              g_assert(v->generation == msg_generation);
              msg_trace("Filterx sync: changed variable in scope, overwriting in message",
                        evt_tag_str("variable", log_msg_get_value_name(filterx_variable_get_nv_handle(v), NULL)));

              g_string_truncate(buffer, 0);
              if (!filterx_object_marshal(v->value, buffer, &t))
                g_assert_not_reached();
              log_msg_set_value_with_type(self->msg, filterx_variable_get_nv_handle(v), buffer->str, buffer->len, t);
              filterx_object_set_dirty(v->value, FALSE);
              filterx_variable_unassign(v);
              v->generation++;
            }
          else
            {
              msg_trace("Filterx sync: variable in scope and message in sync, not doing anything",
                        evt_tag_str("variable", log_msg_get_value_name(filterx_variable_get_nv_handle(v), NULL)));
              v->generation++;
            }
        }
      scope->dirty = FALSE;
    }
  /* FIXME: hack ! */
  self->msg->generation = msg_generation + 1;
}

gsize
filterx_scope_get_alloc_size(FilterXScopeVariableLayout *layout)
{
  guint32 variables_size = layout ? layout->num_variables : 0;
  return sizeof(FilterXScope) + variables_size * sizeof(FilterXVariable);
}

/* The nearest scope from @scope upwards that a variable lookup has to visit:
 * one that owns a variable, or a fork point, as crossing it matters.  This
 * remains valid while a scope exists below: until then its ancestors don't
 * get new variables, they can only lose them to their descendants. */
static inline FilterXScope *
_skip_scopes_without_variables(FilterXScope *scope)
{
  while (scope && !scope->variables_used && !filterx_scope_is_fork_point(scope))
    scope = scope->lookup_parent;
  return scope;
}

void
filterx_scope_init_instance(FilterXScope *storage, gsize storage_size, FilterXScope *parent_scope,
                            FilterXScopeVariableLayout *layout)
{
  gsize alloc_size = filterx_scope_get_alloc_size(layout);
  g_assert(storage_size >= alloc_size);

  FilterXScope *self = storage;
  memset(self, 0, alloc_size);
  self->layout = layout;
  self->variables_size = layout ? layout->num_variables : 0;

  if (parent_scope)
    {
      self->parent_scope = parent_scope;
      self->lookup_parent = _skip_scopes_without_variables(parent_scope);
      self->generation = parent_scope->generation + 1;
      self->dirty = parent_scope->dirty;
      self->syncable = parent_scope->syncable;
      self->msg = parent_scope->msg;
    }
}

void
filterx_scope_clear(FilterXScope *self)
{
  if (self->msg && self->owns_msg)
    log_msg_unref(self->msg);

  /* the borrowed variables have nothing to release */
  guint32 i, owned = self->variables_used;
  for (i = 0; owned && i < self->variables_size; i++)
    {
      FilterXVariable *variable = &self->variables[i];

      if (!variable->variable_type || variable->borrowed)
        continue;

      owned--;
      filterx_variable_clear(variable);
    }

#if SYSLOG_NG_ENABLE_DEBUG
  /* variables_used is exact: we found that many, and there is none after them */
  g_assert(owned == 0);
  for (; i < self->variables_size; i++)
    g_assert(!self->variables[i].variable_type || self->variables[i].borrowed);
#endif
}

FilterXScope *
filterx_scope_new(FilterXScope *parent_scope, FilterXScopeVariableLayout *layout)
{
  gsize alloc_size = filterx_scope_get_alloc_size(layout);
  FilterXScope *self = g_malloc(alloc_size);

  filterx_scope_init_instance(self, alloc_size, parent_scope, layout);
  return self;
}

/* the parent scope of a live scope is borrowed, see owns_parent_and_layout
 * for a duplicate */
void
filterx_scope_free(FilterXScope *self)
{
  if (!self)
    return;

  FilterXScope *parent_scope = self->owns_parent_and_layout ? self->parent_scope : NULL;
  FilterXScopeVariableLayout *layout = self->owns_parent_and_layout ? self->layout : NULL;

  filterx_scope_clear(self);
  g_free(self);

  if (layout)
    filterx_scope_variable_layout_free(layout);
  filterx_scope_free(parent_scope);
}

/* Is the slot of @handle in use in a scope between @self and @scope, an
 * ancestor of @self?  The nearest scope where it is wins, like in a live
 * lookup (_search_and_pull_from_parent_scopes()), even if the variable
 * there is unset, stale or left out of the snapshot. */
static gboolean
_is_hidden_by_a_nearer_scope(FilterXScope *self, FilterXScope *scope, FilterXVariableHandle handle)
{
  for (FilterXScope *nearer = self; nearer != scope; nearer = nearer->parent_scope)
    {
      if (_get_variable_in_use(nearer, handle))
        return TRUE;
    }
  return FALSE;
}

/* @variable is of @self or one of its ancestors */
static gboolean
_variable_needs_dup(FilterXScope *self, FilterXVariable *variable)
{
  if (!variable->variable_type)
    return FALSE;
  /* NOTE: we validate against @self */
  if (!_validate_variable(self, variable))
    return FALSE;
  if (filterx_variable_is_message_tied(variable))
    {
      /* synced before the dup: nothing filterx_scope_sync() would write */
      g_assert(!filterx_variable_is_assigned(variable));
      g_assert(!variable->value || !filterx_object_is_dirty(variable->value));
      return FALSE;
    }
  return variable->value != NULL;
}

static void
_dup_variable(FilterXScope *new_scope, FilterXVariable *target, FilterXVariable *source,
              FilterXScopeValueSnapshotFunc snapshot_value)
{
  g_assert(filterx_variable_is_floating(source));
  filterx_variable_init_instance(target, source->variable_type, source->handle);
  new_scope->variables_used++;

  FilterXObject *value = snapshot_value(source->value);
  filterx_variable_set_value(target, &value, FALSE, new_scope->generation);
  filterx_object_unref(value);
}

static FilterXScope *
_new_dup_scope(FilterXScope *parent, FilterXScopeVariableLayout *layout, LogMessage *msg)
{
  FilterXScope *new_scope = filterx_scope_new(parent, layout);

  new_scope->owns_parent_and_layout = TRUE;
  if (msg)
    filterx_scope_set_message(new_scope, msg);
  return new_scope;
}

/* the declared floating variables visible from @self through its ancestors,
 * flattened into a scope of their own, NULL if there are none */
static FilterXScope *
_dup_ancestors(FilterXScope *self, LogMessage *msg, FilterXScopeValueSnapshotFunc snapshot_value)
{
  GPtrArray *variables = g_ptr_array_new();

  for (FilterXScope *scope = self->parent_scope; scope; scope = scope->parent_scope)
    {
      for (guint32 i = 0; i < scope->variables_size; i++)
        {
          FilterXVariable *variable = &scope->variables[i];

          if (variable->variable_type && !variable->borrowed &&
              !_is_hidden_by_a_nearer_scope(self, scope, variable->handle) &&
              _variable_needs_dup(self, variable) &&
              filterx_variable_is_declared(variable))
            g_ptr_array_add(variables, variable);
        }
    }

  FilterXScope *ancestor_scope = NULL;
  if (variables->len > 0)
    {
      FilterXVariableHandle *handles = g_new(FilterXVariableHandle, variables->len);
      for (guint32 i = 0; i < variables->len; i++)
        handles[i] = ((FilterXVariable *) g_ptr_array_index(variables, i))->handle;
      FilterXScopeVariableLayout *layout = filterx_scope_variable_layout_new_from_handles(handles, variables->len);
      g_free(handles);

      ancestor_scope = _new_dup_scope(NULL, layout, msg);
      for (guint32 i = 0; i < variables->len; i++)
        {
          FilterXVariable *variable = g_ptr_array_index(variables, i);
          gint idx = filterx_scope_variable_layout_get_index(layout, variable->handle);

          _dup_variable(ancestor_scope, &ancestor_scope->variables[idx], variable, snapshot_value);
        }
    }

  g_ptr_array_free(variables, TRUE);
  return ancestor_scope;
}

FilterXScope *
filterx_scope_dup(FilterXScope *self, FilterXScopeValueSnapshotFunc snapshot_value)
{
  /* see the header: @self is synced to the message first.  An ancestor can
   * stay dirty: the sync does not walk them unless @self is syncable */
  g_assert(!filterx_scope_is_dirty(self));

  /* the message as it is right now: the live path goes on writing (and
   * bumping the generation of) the original */
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  LogMessage *msg = self->msg ? log_msg_clone_cow(self->msg, &path_options) : NULL;

  /* the layout of @self, its handles in the same (sorted) order: every
   * scope_var_idx the compiler assigned stays valid, slot i is slot i */
  FilterXScopeVariableLayout *layout =
    filterx_scope_variable_layout_new_from_handles(self->layout ? self->layout->handles : NULL,
                                                   self->layout ? self->layout->num_variables : 0);
  FilterXScope *new_scope = _new_dup_scope(_dup_ancestors(self, msg, snapshot_value), layout, msg);

  for (guint32 i = 0; i < self->variables_size; i++)
    {
      FilterXVariable *variable = &self->variables[i];

      /* a borrowed variable is with its owner, _dup_ancestors() took it from there */
      if (!variable->borrowed && _variable_needs_dup(self, variable))
        _dup_variable(new_scope, &new_scope->variables[i], variable, snapshot_value);
    }

  if (msg)
    log_msg_unref(msg);
  return new_scope;
}
