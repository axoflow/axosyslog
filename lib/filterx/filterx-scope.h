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
  /* owns_parent, owns_layout: a filterx_scope_dup() result, which owns its
   * parent scope and (unless it shares the layout of its parent) its
   * layout, freed along with it
   *
   * is_frame: an atomic frame, see filterx_scope_begin_frame() */
  guint16 dirty:1, syncable:1, owns_parent:1, owns_layout:1, is_frame:1;
  /* the number of forks in progress on this scope, see filterx_eval_begin_fork() */
  guint16 forks;
  FilterXGenCounter generation;
  /* we hold a reference to @msg; a new scope borrows the message of its
   * parent, which outlives it and does not change while it exists */
  guint16 owns_msg:1;
  LogMessage *msg;
  FilterXScope *parent_scope;
  /* the nearest ancestor worth visiting when looking up a variable */
  FilterXScope *lookup_parent;

  FilterXScopeVariableLayout *layout;
  /* the variables we own, the borrowed ones and those moved to a descendant
   * are not counted; may be higher but never lower than the real number */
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
FilterXVariable *filterx_scope_register_variable(FilterXScope *self,
                                                 FilterXVariableType variable_type,
                                                 FilterXVariableHandle handle, gint scope_var_idx);

/* variables and their objects must not be modified */
gboolean filterx_scope_foreach_variable_readonly(FilterXScope *self, FilterXScopeForeachFunc func, gpointer user_data);

gsize filterx_scope_get_alloc_size(FilterXScopeVariableLayout *layout);
void filterx_scope_init_instance(FilterXScope *storage, gsize storage_size, FilterXScope *parent_scope,
                                 FilterXScopeVariableLayout *layout);
void filterx_scope_clear(FilterXScope *self);
FilterXScope *filterx_scope_new(FilterXScope *parent_scope, FilterXScopeVariableLayout *layout);

/*
 * A frame is a transaction on @parent_scope: a scope whose changes become
 * visible in @parent_scope only if they are committed.  The frame copies
 * the variables of its ancestors instead of moving them, as @parent_scope
 * is a fork point while the frame is open.  A frame is either committed or
 * discarded, both release it.
 *
 * With a NULL @layout the frame runs a part of the block of @parent_scope,
 * so it has the same layout (and generation).  Otherwise it runs another
 * block (a named body) under its own @layout: the floating variables of the
 * two are not visible to each other, and those of the frame are dropped on
 * commit.  The layout of @parent_scope has to include the variables of
 * @layout.
 *
 * The frame has the same message as @parent_scope until it changes the
 * message directly: from then on it has a message of its own (a clone, see
 * filterx_eval_make_message_writable()), which a commit hands over to
 * @parent_scope, while @parent_scope keeps the message as it was for a
 * discard.
 */
gsize filterx_scope_get_frame_alloc_size(FilterXScope *parent_scope, FilterXScopeVariableLayout *layout);
void filterx_scope_begin_frame(FilterXScope *storage, gsize storage_size, FilterXScope *parent_scope,
                               FilterXScopeVariableLayout *layout);
void filterx_scope_commit_frame(FilterXScope *self);
void filterx_scope_discard_frame(FilterXScope *self);
/* after a commit or a discard: frees a frame of a duplicate (see
 * filterx_scope_dup()), but not its parent, a no-op for a live frame */
void filterx_scope_free_closed_frame(FilterXScope *self);

static inline gboolean
filterx_scope_is_frame(FilterXScope *self)
{
  return self->is_frame;
}

/* a frame that changed the message directly, see filterx_scope_begin_frame() */
static inline gboolean
filterx_scope_has_message_of_its_own(FilterXScope *self)
{
  return self->msg != self->parent_scope->msg;
}

void filterx_scope_free(FilterXScope *self);

/* Duplicates @self into an independent copy that is safe to keep around
 * (and hand to another thread) past the lifetime of @self, e.g. to resume
 * evaluation later. The result is @self's own variables under @self's own
 * layout (so every scope_var_idx the compiler assigned against @self
 * stays valid), optionally parented onto a second scope holding a
 * flattened snapshot of the declared floating variables visible through
 * @self's ancestor chain (plain floating variables don't survive a scope
 * boundary by design, see filterx_variable_is_declared()).
 * Unless it is an atomic frame (see below), @self has to be synced to the
 * message first (filterx_scope_sync()):
 * message-tied variables are left out altogether, the copy holds a
 * copy-on-write clone of the message as it is at this point and pulls them
 * from there on demand.  Every value is copied with @snapshot_value.
 *
 * If @self is an atomic frame, the open frames are duplicated one by one
 * on top of the duplicate of the scope they are open on (the block), so a
 * resume can still commit or discard each of them.  Nothing is synced
 * then: a sync would commit the changes of the frames early.  Instead,
 * every level gets a message of its own, a clone with the message-tied
 * changes of its own and the levels below written into it, as a sync
 * would write them at the end of the block if the frames were committed.
 *
 * Each scope in the returned chain owns its parent scope and its
 * FilterXScopeVariableLayout (a frame of the same block shares that of its
 * parent), filterx_scope_free() releases them too. */
FilterXScope *filterx_scope_dup(FilterXScope *self, FilterXScopeValueSnapshotFunc snapshot_value);

/* a block to resume in, see filterx_scope_new_resumed(): its layout, and
 * the number of frames opened in it (by an if atomic), not counting the
 * one a call opened for the block itself */
typedef struct _FilterXScopeResumeLevel
{
  FilterXScopeVariableLayout *layout;
  guint num_frames;
} FilterXScopeResumeLevel;

/* A scope to resume @snapshot (a filterx_scope_dup() result) in a different
 * compilation of the same blocks, e.g. after a config reload: the
 * scope_var_idx values of the new expressions are only valid against their
 * own layouts.  @levels describes the new blocks: that of the filterx pipe
 * first, then the named body of each call the snapshot was taken in.
 *
 * The new scope of the first block starts out empty, and its variables are
 * found in @snapshot through the parent chain by handle. It has the
 * generation of @snapshot, so the plain floating variables of the suspended
 * block stay visible, as they would in a resume without the reload.
 *
 * If @snapshot has open frames (see filterx_scope_dup()), the new scope
 * takes the place of the block they are open on, and each frame is moved
 * to a frame of its own under the layout of its new block on top of it, the
 * innermost one returned: the new expressions find the variables of the
 * frames by their slots, and a commit or discard works as before the
 * reload.  A variable of a frame that the new compilation has no slot for
 * is not referenced by it and is dropped.
 *
 * Returns NULL and leaves @snapshot alone if its frames are not those of
 * @levels: the new expressions would not close the frames that are open.
 * Otherwise takes over @snapshot and copies the layouts: the result is
 * freed along with all of them by filterx_scope_free(). */
FilterXScope *filterx_scope_new_resumed(FilterXScope *snapshot, const FilterXScopeResumeLevel *levels,
                                        guint num_levels);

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

static inline FilterXObject *
filterx_scope_get_variable(FilterXScope *self, FilterXVariable *v)
{
  return filterx_variable_get_value(v);
}

static inline void
filterx_scope_set_variable(FilterXScope *self, FilterXVariable *v, FilterXObject **value, gboolean assignment)
{
  if (v->borrowed)
    self->variables_used++;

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
  if (v->borrowed)
    self->variables_used++;

  if (filterx_variable_is_floating(v))
    filterx_variable_unset_value(v, self->generation);
  else
    filterx_variable_unset_value(v, self->msg->generation);
}

static inline void
filterx_scope_set_message(FilterXScope *self, LogMessage *msg)
{
  if (msg == self->msg)
    return;
  if (self->msg && self->owns_msg)
    log_msg_unref(self->msg);
  self->msg = log_msg_ref(msg);
  self->owns_msg = TRUE;
}

/*
 * A scope is a fork point while at least one fork is in progress on it:
 * the branches of the fork must leave its variables alone, so they copy
 * instead of moving them (see filterx_scope_pull_variable_from_parents()).
 * Forks nest, each mark is undone by an unmark once its fork ended.
 */
static inline void
filterx_scope_mark_fork_point(FilterXScope *self)
{
  self->forks++;
}

static inline void
filterx_scope_unmark_fork_point(FilterXScope *self)
{
  g_assert(self->forks > 0);
  self->forks--;
}

static inline gboolean
filterx_scope_is_fork_point(FilterXScope *self)
{
  return self->forks > 0;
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
