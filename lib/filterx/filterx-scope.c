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
#include "filterx/filterx-scope-stats.h"

#include <stdio.h>

FilterXScopeStats filterx_scope_stats;

static void
_filterx_scope_stats_dump(void)
{
  FilterXScopeStats *s = &filterx_scope_stats;
  fprintf(stderr, "FXSS lookups=%" G_GUINT64_FORMAT " lookups_for_overwrite=%" G_GUINT64_FORMAT "\n", s->lookups, s->lookups_for_overwrite);
  fprintf(stderr, "FXSS pulls=%" G_GUINT64_FORMAT " not_found=%" G_GUINT64_FORMAT " not_found_levels=%" G_GUINT64_FORMAT " stale=%" G_GUINT64_FORMAT "\n",
          s->pulls, s->pulls_not_found, s->pulls_not_found_levels, s->pulls_stale);
  fprintf(stderr, "FXSS pull_mode move=%" G_GUINT64_FORMAT " copy=%" G_GUINT64_FORMAT " copy_with_value=%" G_GUINT64_FORMAT " without_value=%" G_GUINT64_FORMAT "\n",
          s->pulls_move, s->pulls_copy, s->pulls_copy_with_value, s->pulls_without_value);
  fprintf(stderr, "FXSS pull_borrow=%" G_GUINT64_FORMAT "\n", s->pulls_borrow);
  fprintf(stderr, "FXSS pulls_found_by_depth");
  for (gint i = 1; i < FXSS_DEPTH_BUCKETS; i++)
    fprintf(stderr, " %d%s=%" G_GUINT64_FORMAT, i, i == FXSS_DEPTH_BUCKETS - 1 ? "+" : "", s->pulls_found[i]);
  fprintf(stderr, "\n");
  fprintf(stderr, "FXSS scopes=%" G_GUINT64_FORMAT " layout_slots=%" G_GUINT64_FORMAT " used_slots=%" G_GUINT64_FORMAT "\n",
          s->scopes, s->scope_layout_slots, s->scope_used_slots);
  static const gchar *buckets[] = {"0", "1-2", "3-4", "5-8", "9-16", "17-32", "33-64", "65+"};
  fprintf(stderr, "FXSS layout_size_hist");
  for (gint i = 0; i < 8; i++)
    fprintf(stderr, " %s=%" G_GUINT64_FORMAT, buckets[i], s->scope_layout_hist[i]);
  fprintf(stderr, "\n");
  fprintf(stderr, "FXSS pipes_queued=%" G_GUINT64_FORMAT " next_is_filterx=%" G_GUINT64_FORMAT " with_parent_context=%" G_GUINT64_FORMAT " forks_begun=%" G_GUINT64_FORMAT "\n",
          s->pipes_queued, s->pipes_next_is_filterx, s->pipes_with_parent_context, s->forks_begun);
}

void
filterx_scope_stats_register_dump(void)
{
  static gsize registered;
  if (g_once_init_enter(&registered))
    {
      atexit(_filterx_scope_stats_dump);
      g_once_init_leave(&registered, 1);
    }
}

typedef enum _FilterXVariablePullMode
{
  FX_VAR_PULL_COPY,
  FX_VAR_PULL_MOVE,
  /* take the variable but not its value: the caller is about to overwrite it */
  FX_VAR_PULL_WITHOUT_VALUE,
  /* share the variable of the parent without a reference of our own: the
   * scope of a read-only block, which never changes it, and the parent
   * outlives the evaluation of the block */
  FX_VAR_PULL_BORROW,
} FilterXVariablePullMode;

/*
 * The bitmap of the slots taken (after the slots, see
 * filterx_scope_get_alloc_size()): the walks over the variables of a scope
 * (clear, commit, sync) visit those only.  A scope is laid out for its whole
 * block (and the bodies it calls), while a message, or an atomic frame,
 * touches a few of its variables.  A bit is set where a slot is taken, on the
 * slow paths: the lookups check the (zeroed) slots themselves.  A slot of a
 * bit set may be unused again, e.g. its variable was moved to a child scope.
 */
#define SCOPE_BITMAP_WORDS(n) (((n) + 63) / 64)

static inline guint64 *
_slot_bitmap(FilterXScope *self)
{
  return (guint64 *) &self->variables[self->variables_size];
}

static inline void
_mark_slot_taken(FilterXScope *self, FilterXVariable *v)
{
  guint32 idx = v - self->variables;

  _slot_bitmap(self)[idx >> 6] |= G_GUINT64_CONSTANT(1) << (idx & 63);
}

/* the body may use continue, a break in it works like a continue */
#define foreach_taken_slot(scope, i) \
  for (guint32 _word = 0, _words = SCOPE_BITMAP_WORDS((scope)->variables_size); _word < _words; _word++) \
    for (guint64 _bits = _slot_bitmap(scope)[_word]; _bits; _bits &= _bits - 1) \
      for (guint32 i = _word * 64 + __builtin_ctzll(_bits), _once = 1; _once; _once = 0)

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

static FilterXVariable *
_pull_variable_from_parent_scope(FilterXScope *self, FilterXVariablePullMode pull_mode,
                                 FilterXVariable *parent_variable, FilterXVariable *output)
{
  *output = *parent_variable;
  self->variables_used++;
  _mark_slot_taken(self, output);
  if (pull_mode == FX_VAR_PULL_BORROW)
    {
      output->borrowed = TRUE;
      FXSS_INC(pulls_borrow);
      return output;
    }
  if (pull_mode == FX_VAR_PULL_MOVE)
    FXSS_INC(pulls_move);
  else if (pull_mode == FX_VAR_PULL_COPY)
    {
      FXSS_INC(pulls_copy);
      if (output->value)
        FXSS_INC(pulls_copy_with_value);
    }
  else
    FXSS_INC(pulls_without_value);
  if (output->value)
    {
      if (pull_mode == FX_VAR_PULL_COPY)
        {
          output->value = filterx_object_copy(output->value);
          /* a change made in place and not synced yet is a change of the
           * copy too: the copy may replace the original, see
           * filterx_scope_commit_frame() */
          if (filterx_object_is_dirty(parent_variable->value))
            filterx_object_set_dirty(output->value, TRUE);
        }
      else if (pull_mode == FX_VAR_PULL_WITHOUT_VALUE)
        output->value = NULL;
      else if (pull_mode == FX_VAR_PULL_MOVE)
        {
          /* move variable without creating refs/copies from a scope that won't be ever used */
          parent_variable->value = NULL;
        }
    }

  if (pull_mode == FX_VAR_PULL_MOVE)
    parent_variable->variable_type = FX_VAR_NONE;

  msg_trace("Filterx scope, pulling scope variable",
            evt_tag_str("variable", log_msg_get_value_name((filterx_variable_get_nv_handle(output)), NULL)));
  return output;
}

static inline FilterXVariable *
_search_and_pull_from_parent_scopes(FilterXScope *self, FilterXVariableHandle handle, FilterXVariable *output,
                                    FilterXVariablePullMode fork_pull_mode)
{
  gboolean crossed_fork_point = FALSE;
  G_GNUC_UNUSED gint depth = 0;
  G_GNUC_UNUSED gpointer fork_owner = NULL;

  FXSS_INC(pulls);
  for (FilterXScope *scope = self->parent_scope; scope; scope = scope->parent_scope)
    {
      depth++;
      if (filterx_scope_is_fork_point(scope))
        {
          if (!crossed_fork_point)
            fork_owner = scope->fork_owner;
          crossed_fork_point = TRUE;
        }

      FilterXVariable *v = _get_variable_in_use(scope, handle);
      if (v)
        {
          /* NOTE: we validate against @self */
          if (_validate_variable(self, v))
            {
              FXSS_INC(pulls_found[MIN(depth, FXSS_DEPTH_BUCKETS - 1)]);
              FilterXVariablePullMode pull_mode = crossed_fork_point ? fork_pull_mode : FX_VAR_PULL_MOVE;
              if (self->layout && self->layout->read_only)
                pull_mode = FX_VAR_PULL_BORROW;
#if FILTERX_SCOPE_STATS
              if (pull_mode == FX_VAR_PULL_COPY && v->value)
                filterx_scope_stats_fork_copy(fork_owner);
#endif
              return _pull_variable_from_parent_scope(self, pull_mode, v, output);
            }
          else
            {
              FXSS_INC(pulls_stale);
              msg_trace("Filterx scope, not pulling stale scope variable",
                        evt_tag_str("variable", log_msg_get_value_name((filterx_variable_get_nv_handle(v)), NULL)));
            }

          return NULL;
        }
    }

  FXSS_INC(pulls_not_found);
  FXSS_ADD(pulls_not_found_levels, depth);
  return NULL;
}

FilterXVariable *
filterx_scope_lookup_variable(FilterXScope *self, FilterXVariableHandle handle, gint scope_var_idx)
{
  FXSS_INC(lookups);
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);

  FilterXVariable *v = &self->variables[scope_var_idx];

  if (G_UNLIKELY(!v->variable_type))
    return _search_and_pull_from_parent_scopes(self, handle, v, FX_VAR_PULL_COPY);

  if (_validate_variable(self, v))
    return v;

  return NULL;
}

/*
 * Like filterx_scope_lookup_variable(), for a caller that overwrites the
 * value right away: a variable pulled across a fork point keeps its type, but
 * its value is not copied.
 */
FilterXVariable *
filterx_scope_lookup_variable_for_overwrite(FilterXScope *self, FilterXVariableHandle handle, gint scope_var_idx)
{
  FXSS_INC(lookups_for_overwrite);
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);

  FilterXVariable *v = &self->variables[scope_var_idx];

  if (G_UNLIKELY(!v->variable_type))
    return _search_and_pull_from_parent_scopes(self, handle, v, FX_VAR_PULL_WITHOUT_VALUE);

  if (_validate_variable(self, v))
    return v;

  return NULL;
}

/* like filterx_scope_lookup_variable(), without pulling the variable from a parent scope */
FilterXVariable *
filterx_scope_lookup_own_variable(FilterXScope *self, gint scope_var_idx)
{
  g_assert(scope_var_idx >= 0 && scope_var_idx < self->variables_size);

  FilterXVariable *v = &self->variables[scope_var_idx];

  if (!v->variable_type || !_validate_variable(self, v))
    return NULL;

  return v;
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
  filterx_variable_init_instance(v, variable_type, handle);
  self->variables_used++;
  _mark_slot_taken(self, v);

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
      foreach_taken_slot(scope, i)
        {
          FilterXVariable *variable = &scope->variables[i];

          if (!variable->variable_type || !variable->value || variable->borrowed)
            continue;

          /* NOTE: we validate against @self */
          if (!_validate_variable(self, variable))
            continue;

          if (g_hash_table_contains(already_found, GSIZE_TO_POINTER(variable->handle)))
            continue;

          /* objects are not pulled into the current scope (not cloned), so this is a readonly view */
          if (!func(variable, user_data))
            {
              result = FALSE;
              goto exit;
            }

          g_hash_table_add(already_found, GSIZE_TO_POINTER(variable->handle));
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
      foreach_taken_slot(scope, i)
        {
          FilterXVariable *v = &scope->variables[i];
          if (!v->variable_type || v->borrowed)
            continue;

          if (filterx_variable_is_message_tied(v) || filterx_variable_is_declared(v))
            _filterx_scope_make_object_direct(&v->value);
        }
    }
}

/* filterx_scope_sync() writes the message-tied @v to the message: it was
 * unset, assigned or changed in place since it was taken from there */
static inline gboolean
_variable_is_out_of_sync(FilterXVariable *v, LogMessage *msg)
{
  if (!v->value)
    return log_msg_is_value_set(msg, filterx_variable_get_nv_handle(v));
  return filterx_variable_is_assigned(v) || filterx_object_is_dirty(v->value);
}

/* the message-tied @v to @msg, which is writable, @v is left alone */
static void
_write_variable_to_message(FilterXVariable *v, LogMessage *msg, GString **buffer)
{
  NVHandle handle = filterx_variable_get_nv_handle(v);

  if (!v->value)
    {
      log_msg_unset_value(msg, handle);
      return;
    }

  LogMessageValueType t;

  if (!*buffer)
    *buffer = scratch_buffers_alloc();
  g_string_truncate(*buffer, 0);
  if (!filterx_object_marshal(v->value, *buffer, &t))
    g_assert_not_reached();
  log_msg_set_value_with_type(msg, handle, (*buffer)->str, (*buffer)->len, t);
}

/*
 * 1) sync objects to message
 * 2) drop undeclared objects
 */
void
filterx_scope_sync(FilterXScope *self, LogMessage **pmsg, const LogPathOptions *path_options)
{
  filterx_scope_set_message(self, *pmsg);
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
      foreach_taken_slot(scope, i)
        {
          FilterXVariable *v = &scope->variables[i];
          if (!v->variable_type || v->borrowed)
            continue;

          /* we don't need to sync the value if:
           *
           *  1) this is a floating variable; OR
           *
           *  2) the value was extracted from the message but was not changed in
           *     place (for mutable objects), and was not assigned to.
           *
           */
          if (filterx_variable_is_floating(v))
            {
              /* we could unset undeclared, floating values here as we are
               * transitioning to the next filterx block.  But this is also
               * addressed by the variable generation counter mechanism.  This
               * means that we will unset those if some expr actually refers to
               * it.  Also, we skip the entire sync exercise, unless we have
               * message tied values, so we need to work even if floating
               * variables are not synced.
               *
               * With that said, let's not clear these.
               */
            }
          else if (_variable_is_out_of_sync(v, self->msg))
            {
              filterx_scope_set_message(self, log_msg_make_writable(pmsg, path_options));
              g_assert(v->generation == msg_generation);

              msg_trace(v->value
                        ? "Filterx sync: changed variable in scope, overwriting in message"
                        : "Filterx sync: whiteout variable, unsetting in message",
                        evt_tag_str("variable", log_msg_get_value_name(filterx_variable_get_nv_handle(v), NULL)));
              _write_variable_to_message(v, self->msg, &buffer);
              if (v->value)
                filterx_object_set_dirty(v->value, FALSE);
              filterx_variable_unassign(v);
              v->generation++;
            }
          else if (v->value == NULL)
            {
              /* unset in the message too */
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
  return sizeof(FilterXScope) + variables_size * sizeof(FilterXVariable) +
         SCOPE_BITMAP_WORDS(variables_size) * sizeof(guint64);
}

void
filterx_scope_init_instance(FilterXScope *storage, gsize storage_size, FilterXScope *parent_scope,
                            FilterXScopeVariableLayout *layout)
{
  gsize alloc_size = filterx_scope_get_alloc_size(layout);
  g_assert(storage_size >= alloc_size);

  FilterXScope *self = storage;
  FXSS_REGISTER_DUMP();
  FXSS_INC(scopes);
#if FILTERX_SCOPE_STATS
  guint32 n = layout ? layout->num_variables : 0;
  FXSS_ADD(scope_layout_slots, n);
  FXSS_INC(scope_layout_hist[n == 0 ? 0 : n <= 2 ? 1 : n <= 4 ? 2 : n <= 8 ? 3 : n <= 16 ? 4 : n <= 32 ? 5 : n <= 64 ? 6 : 7]);
#endif
  memset(self, 0, alloc_size);
  self->layout = layout;
  self->variables_size = layout ? layout->num_variables : 0;

  if (parent_scope)
    {
      self->parent_scope = parent_scope;
      self->generation = parent_scope->generation + 1;
      self->dirty = parent_scope->dirty;
      self->syncable = parent_scope->syncable;
      self->msg = parent_scope->msg;
    }
}

void
filterx_scope_clear(FilterXScope *self)
{
  FXSS_ADD(scope_used_slots, self->variables_used);
  if (self->msg && self->owns_msg)
    log_msg_unref(self->msg);

  foreach_taken_slot(self, i)
    filterx_variable_clear(&self->variables[i]);
}

FilterXScope *
filterx_scope_new(FilterXScope *parent_scope, FilterXScopeVariableLayout *layout)
{
  gsize alloc_size = filterx_scope_get_alloc_size(layout);
  FilterXScope *self = g_malloc(alloc_size);

  filterx_scope_init_instance(self, alloc_size, parent_scope, layout);
  return self;
}

gsize
filterx_scope_get_frame_alloc_size(FilterXScope *parent_scope, FilterXScopeVariableLayout *layout)
{
  return filterx_scope_get_alloc_size(layout ? : parent_scope->layout);
}

void
filterx_scope_begin_frame(FilterXScope *storage, gsize storage_size, FilterXScope *parent_scope,
                          FilterXScopeVariableLayout *layout)
{
  if (layout)
    {
      /* another block: a generation of its own, so the floating variables
       * of @parent_scope and the frame are not visible to each other */
      filterx_scope_init_instance(storage, storage_size, parent_scope, layout);
    }
  else
    {
      filterx_scope_init_instance(storage, storage_size, parent_scope, parent_scope->layout);
      /* the same block: floating variables of @parent_scope are not stale in
       * the frame, and the ones set in the frame stay valid once committed */
      storage->generation = parent_scope->generation;
    }
  storage->is_frame = TRUE;
  filterx_scope_mark_fork_point(parent_scope);
}

/* @self takes the slot of @handle in @parent: what an assignment in
 * @parent would do, minus the value, which @self has already */
static void
_take_slot_in_parent(FilterXScope *parent, gint parent_idx, FilterXVariable *variable)
{
  FilterXVariable *parent_slot = &parent->variables[parent_idx];

  /* the variable of an ancestor that @variable shadows from now on is taken
   * over (and the ancestor's slot cleared, if no fork point is in between),
   * see FX_VAR_PULL_WITHOUT_VALUE: filterx_scope_sync() would write it back
   * to the message, too.  A shadowed floating variable is not synced and a
   * lookup finds the nearest one, it stays where it is, like after an
   * assignment, see _assign_variable_in_scope() in expr-variable.c */
  if (!parent_slot->variable_type &&
      (filterx_variable_is_floating(variable) ||
       !_search_and_pull_from_parent_scopes(parent, variable->handle, parent_slot, FX_VAR_PULL_WITHOUT_VALUE)))
    parent->variables_used++;
  _mark_slot_taken(parent, parent_slot);

  filterx_variable_clear(parent_slot);
  *parent_slot = *variable;

  variable->variable_type = FX_VAR_NONE;
  variable->value = NULL;
}

void
filterx_scope_commit_frame(FilterXScope *self)
{
  FilterXScope *parent = self->parent_scope;

  /* the pulls below are of @parent, past the fork point we made */
  filterx_scope_unmark_fork_point(parent);

  gboolean same_block = self->layout == parent->layout;

  foreach_taken_slot(self, i)
    {
      FilterXVariable *variable = &self->variables[i];

      if (!variable->variable_type || variable->borrowed)
        continue;

      if (same_block)
        {
          _take_slot_in_parent(parent, i, variable);
          continue;
        }

      /* the floating variables of another block are local to it */
      if (filterx_variable_is_floating(variable) && !filterx_variable_is_declared(variable))
        continue;

      /* the layout of a block includes the variables of the bodies it
       * calls, see filterx_scope_variable_layout_new() */
      gint parent_idx = filterx_scope_variable_layout_get_index(parent->layout, variable->handle);
      g_assert(parent_idx >= 0);
      _take_slot_in_parent(parent, parent_idx, variable);
    }

  parent->dirty |= self->dirty;
  parent->syncable |= self->syncable;
  if (self->msg != parent->msg)
    filterx_scope_set_message(parent, self->msg);

  filterx_scope_clear(self);
}

void
filterx_scope_discard_frame(FilterXScope *self)
{
  filterx_scope_unmark_fork_point(self->parent_scope);
  filterx_scope_clear(self);
}

/* a live frame is in the storage of the evaluation that opened it */
void
filterx_scope_free_closed_frame(FilterXScope *self)
{
  if (!self->owns_parent)
    return;

  if (self->owns_layout)
    filterx_scope_variable_layout_free(self->layout);
  g_free(self);
}

/* the parent scope of a live scope is borrowed, see owns_parent for a
 * duplicate */
void
filterx_scope_free(FilterXScope *self)
{
  if (!self)
    return;

  FilterXScope *parent_scope = self->owns_parent ? self->parent_scope : NULL;
  FilterXScopeVariableLayout *layout = self->owns_layout ? self->layout : NULL;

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
      /* no slots, e.g. no layout: nothing to hide */
      if (!nearer->variables_size)
        continue;
      if (_get_variable_in_use(nearer, handle))
        return TRUE;
    }
  return FALSE;
}

/* @variable is of @self or one of its ancestors.  The message-tied ones
 * are never duplicated: they are in the message of the duplicate, either
 * @synced (by the caller) or written there by the duplication */
static gboolean
_variable_needs_dup(FilterXScope *self, FilterXVariable *variable, gboolean synced)
{
  if (!variable->variable_type)
    return FALSE;
  /* NOTE: we validate against @self */
  if (!_validate_variable(self, variable))
    return FALSE;
  if (filterx_variable_is_message_tied(variable))
    {
      /* synced before the dup: nothing filterx_scope_sync() would write */
      g_assert(!synced || !filterx_variable_is_assigned(variable));
      g_assert(!synced || !variable->value || !filterx_object_is_dirty(variable->value));
      return FALSE;
    }
  return variable->value != NULL;
}

static void
_dup_variable(FilterXScope *new_scope, gint target_idx, FilterXVariable *source,
              FilterXScopeValueSnapshotFunc snapshot_value)
{
  g_assert(filterx_variable_is_floating(source));
  FilterXVariable *target = &new_scope->variables[target_idx];
  filterx_variable_init_instance(target, source->variable_type, source->handle);
  new_scope->variables_used++;
  _mark_slot_taken(new_scope, target);

  FilterXObject *value = snapshot_value(source->value);
  filterx_variable_set_value(target, &value, FALSE, new_scope->generation);
  filterx_object_unref(value);
}

static FilterXScope *
_new_dup_scope(FilterXScope *parent, FilterXScopeVariableLayout *layout, LogMessage *msg)
{
  FilterXScope *new_scope = filterx_scope_new(parent, layout);

  new_scope->owns_parent = TRUE;
  new_scope->owns_layout = TRUE;
  if (msg)
    {
      filterx_scope_set_message(new_scope, msg);
      /* the same message as the parent's: borrowed so far, but a dup lives on its own */
      if (!new_scope->owns_msg)
        {
          log_msg_ref(msg);
          new_scope->owns_msg = TRUE;
        }
    }
  return new_scope;
}

/* the declared floating variables visible from @self through its ancestors,
 * flattened into a scope of their own, NULL if there are none */
static FilterXScope *
_dup_ancestors(FilterXScope *self, LogMessage *msg, gboolean synced, FilterXScopeValueSnapshotFunc snapshot_value)
{
  GPtrArray *variables = g_ptr_array_new();

  for (FilterXScope *scope = self->parent_scope; scope; scope = scope->parent_scope)
    {
      foreach_taken_slot(scope, i)
        {
          FilterXVariable *variable = &scope->variables[i];

          if (variable->variable_type && !variable->borrowed &&
              !_is_hidden_by_a_nearer_scope(self, scope, variable->handle) &&
              _variable_needs_dup(self, variable, synced) &&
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

          _dup_variable(ancestor_scope, idx, variable, snapshot_value);
        }
    }

  g_ptr_array_free(variables, TRUE);
  return ancestor_scope;
}

/* @self (a block scope, not a frame) under its own layout on top of its
 * flattened ancestors, all with @msg */
static FilterXScope *
_dup_block_scope(FilterXScope *self, LogMessage *msg, gboolean synced, FilterXScopeValueSnapshotFunc snapshot_value)
{
  /* the layout of @self, its handles in the same (sorted) order: every
   * scope_var_idx the compiler assigned stays valid, slot i is slot i */
  FilterXScopeVariableLayout *layout =
    filterx_scope_variable_layout_new_from_handles(self->layout ? self->layout->handles : NULL,
                                                   self->layout ? self->layout->num_variables : 0);
  FilterXScope *new_scope = _new_dup_scope(_dup_ancestors(self, msg, synced, snapshot_value), layout, msg);

  foreach_taken_slot(self, i)
    {
      FilterXVariable *variable = &self->variables[i];

      if (_variable_needs_dup(self, variable, synced))
        _dup_variable(new_scope, i, variable, snapshot_value);
    }
  return new_scope;
}

/* the message-tied changes of @scope to @msg, as filterx_scope_sync()
 * would write them, but leaving @scope alone */
static void
_write_unsynced_variables(FilterXScope *scope, LogMessage *msg, GString **buffer)
{
  foreach_taken_slot(scope, i)
    {
      FilterXVariable *v = &scope->variables[i];

      if (!v->variable_type || v->borrowed || filterx_variable_is_floating(v))
        continue;
      if (_variable_is_out_of_sync(v, msg))
        _write_variable_to_message(v, msg, buffer);
    }
}

/* the message-tied changes of @block and of the ancestors a sync of
 * @block would walk (see filterx_scope_sync()), the farthest first, so
 * that the nearest wins */
static void
_write_unsynced_variables_of_block(FilterXScope *block, LogMessage *msg, GString **buffer)
{
  GPtrArray *scopes = g_ptr_array_new();

  /* @block is a fork point, but only because of the frames open on it */
  g_ptr_array_add(scopes, block);
  for (FilterXScope *scope = block->parent_scope;
       scope && filterx_scope_is_dirty(scope) && !filterx_scope_is_fork_point(scope);
       scope = scope->parent_scope)
    g_ptr_array_add(scopes, scope);

  for (gint i = scopes->len - 1; i >= 0; i--)
    _write_unsynced_variables(g_ptr_array_index(scopes, i), msg, buffer);
  g_ptr_array_free(scopes, TRUE);
}

/* the open frame @frame on top of @parent, the duplicate of the level
 * below, with @msg */
static FilterXScope *
_dup_frame(FilterXScope *frame, FilterXScope *parent, LogMessage *msg, FilterXScopeValueSnapshotFunc snapshot_value)
{
  /* see filterx_scope_begin_frame() and filterx_scope_commit_frame(): the
   * layout tells whether the frame runs a part of the block of its parent */
  gboolean same_block = frame->layout == frame->parent_scope->layout;
  FilterXScopeVariableLayout *layout = same_block
                                       ? parent->layout
                                       : filterx_scope_variable_layout_new_from_handles(frame->layout->handles,
                                         frame->layout->num_variables);
  FilterXScope *new_scope = _new_dup_scope(parent, layout, msg);

  new_scope->owns_layout = !same_block;
  new_scope->is_frame = TRUE;
  if (same_block)
    new_scope->generation = parent->generation;
  filterx_scope_mark_fork_point(parent);

  foreach_taken_slot(frame, i)
    {
      FilterXVariable *variable = &frame->variables[i];

      if (!variable->variable_type || variable->borrowed || filterx_variable_is_message_tied(variable))
        continue;
      if (!_validate_variable(frame, variable))
        continue;
      /* an unset one too: it hides the variable of the parent once committed */
      _dup_variable(new_scope, i, variable, snapshot_value);
    }
  return new_scope;
}

static LogMessage *
_clone_message(LogMessage *msg)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  return log_msg_clone_cow(msg, &path_options);
}

/* the frames open on top of @self, the outermost first, and the scope
 * they are open on in @block: frames are opened and closed within the
 * evaluation of a block, so they are on top of its scope */
static GPtrArray *
_collect_open_frames(FilterXScope *self, FilterXScope **block)
{
  GPtrArray *frames = g_ptr_array_new();
  FilterXScope *scope = self;

  for (; filterx_scope_is_frame(scope); scope = scope->parent_scope)
    g_ptr_array_insert(frames, 0, scope);
  *block = scope;
  return frames;
}

/* @self is a frame, see the header */
static FilterXScope *
_dup_frames(FilterXScope *self, FilterXScopeValueSnapshotFunc snapshot_value)
{
  FilterXScope *block;
  GPtrArray *frames = _collect_open_frames(self, &block);

  GString *buffer = NULL;

  LogMessage *msg = _clone_message(block->msg);
  _write_unsynced_variables_of_block(block, msg, &buffer);
  FilterXScope *new_scope = _dup_block_scope(block, msg, FALSE, snapshot_value);
  log_msg_unref(msg);

  for (guint i = 0; i < frames->len; i++)
    {
      FilterXScope *frame = g_ptr_array_index(frames, i);

      if (filterx_scope_has_message_of_its_own(frame))
        {
          /* the changes below, then those of the frame, like a sync at the
           * end of the block after the frame is committed */
          msg = _clone_message(frame->msg);
          _write_unsynced_variables_of_block(block, msg, &buffer);
          for (guint j = 0; j < i; j++)
            _write_unsynced_variables(g_ptr_array_index(frames, j), msg, &buffer);
        }
      else
        {
          /* the changes below are in the message of the level below */
          msg = _clone_message(new_scope->msg);
        }
      _write_unsynced_variables(frame, msg, &buffer);
      new_scope = _dup_frame(frame, new_scope, msg, snapshot_value);
      log_msg_unref(msg);
    }

  g_ptr_array_free(frames, TRUE);
  return new_scope;
}

FilterXScope *
filterx_scope_dup(FilterXScope *self, FilterXScopeValueSnapshotFunc snapshot_value)
{
  if (filterx_scope_is_frame(self))
    return _dup_frames(self, snapshot_value);

  /* see the header: @self is synced to the message first.  An ancestor can
   * stay dirty: the sync does not walk them unless @self is syncable */
  g_assert(!filterx_scope_is_dirty(self));

  /* the message as it is right now: the live path goes on writing (and
   * bumping the generation of) the original */
  LogMessage *msg = self->msg ? _clone_message(self->msg) : NULL;
  FilterXScope *new_scope = _dup_block_scope(self, msg, TRUE, snapshot_value);

  if (msg)
    log_msg_unref(msg);
  return new_scope;
}

/* the frame of a call has the layout of the body, others share the one
 * they are open on */
static inline gboolean
_is_frame_of_call(FilterXScope *frame)
{
  return frame->layout != frame->parent_scope->layout;
}

static FilterXScopeVariableLayout *
_copy_layout(FilterXScopeVariableLayout *layout)
{
  return filterx_scope_variable_layout_new_from_handles(layout ? layout->handles : NULL,
                                                        layout ? layout->num_variables : 0);
}

/* the open frame @frame of a snapshot as a frame on @parent: under the
 * layout of @parent, or a copy of @body_layout if it is the frame of a
 * call.  Its variables are moved over by handle, a variable with no slot in
 * that layout is dropped with @frame.  @caller_layout is the layout of the
 * block that called the one of @frame, NULL if it was not called. */
static FilterXScope *
_move_frame(FilterXScope *frame, FilterXScope *parent, FilterXScopeVariableLayout *body_layout,
            FilterXScopeVariableLayout *caller_layout)
{
  FilterXScope *new_scope = filterx_scope_new(parent, body_layout ? _copy_layout(body_layout) : parent->layout);

  new_scope->owns_parent = TRUE;
  new_scope->owns_layout = body_layout != NULL;
  new_scope->is_frame = TRUE;
  new_scope->generation = body_layout ? frame->generation : parent->generation;
  new_scope->dirty |= frame->dirty;
  new_scope->syncable |= frame->syncable;
  filterx_scope_set_message(new_scope, frame->msg);
  filterx_scope_mark_fork_point(parent);

  foreach_taken_slot(frame, i)
    {
      FilterXVariable *variable = &frame->variables[i];

      if (!variable->variable_type)
        continue;

      gint idx = filterx_scope_variable_layout_get_index(new_scope->layout, variable->handle);
      if (idx < 0)
        continue;

      /* the generation of the frame is that of its block (see
       * _dup_frame()), which is the generation of @parent */
      new_scope->variables[idx] = *variable;
      new_scope->variables_used++;
      _mark_slot_taken(new_scope, &new_scope->variables[idx]);
      variable->variable_type = FX_VAR_NONE;
      variable->value = NULL;

      /* not declared anymore: local to the body, the caller has no slot for it */
      if (caller_layout && filterx_variable_is_declared(&new_scope->variables[idx]) &&
          filterx_scope_variable_layout_get_index(caller_layout, new_scope->variables[idx].handle) < 0)
        new_scope->variables[idx].variable_type = FX_VAR_FLOATING;
    }
  return new_scope;
}

static gboolean
_frames_match_levels(GPtrArray *frames, const FilterXScopeResumeLevel *levels, guint num_levels)
{
  guint level = 0;
  guint num_frames = 0;

  for (guint i = 0; i < frames->len; i++)
    {
      if (!_is_frame_of_call(g_ptr_array_index(frames, i)))
        {
          num_frames++;
          continue;
        }
      if (level + 1 >= num_levels || levels[level].num_frames != num_frames)
        return FALSE;
      level++;
      num_frames = 0;
    }
  return level + 1 == num_levels && levels[level].num_frames == num_frames;
}

FilterXScope *
filterx_scope_new_resumed(FilterXScope *snapshot, const FilterXScopeResumeLevel *levels, guint num_levels)
{
  FilterXScope *block;
  GPtrArray *frames = _collect_open_frames(snapshot, &block);

  if (!_frames_match_levels(frames, levels, num_levels))
    {
      g_ptr_array_free(frames, TRUE);
      return NULL;
    }

  g_assert(block->owns_parent);

  FilterXScope *new_scope = _new_dup_scope(block, _copy_layout(levels[0].layout), NULL);

  new_scope->generation = block->generation;

  if (frames->len == 0)
    {
      g_ptr_array_free(frames, TRUE);
      return new_scope;
    }

  /* the new expressions index the variables of the frames by the new
   * layouts too, so the frames cannot stay on top of @block the way the
   * variables of the block do: each one is moved to a level of its own */
  guint level = 0;
  for (guint i = 0; i < frames->len; i++)
    {
      FilterXScope *frame = g_ptr_array_index(frames, i);
      FilterXScopeVariableLayout *body_layout = NULL;

      if (_is_frame_of_call(frame))
        body_layout = levels[++level].layout;
      new_scope = _move_frame(frame, new_scope, body_layout, level > 0 ? levels[level - 1].layout : NULL);
    }

  /* the moved frames were the only ones open on @block.  The innermost one
   * goes first, as a frame may borrow the layout of the one it is open on */
  filterx_scope_unmark_fork_point(block);
  for (guint i = frames->len; i > 0; i--)
    {
      FilterXScope *frame = g_ptr_array_index(frames, i - 1);

      frame->owns_parent = FALSE;
      filterx_scope_free(frame);
    }
  g_ptr_array_free(frames, TRUE);
  return new_scope;
}
