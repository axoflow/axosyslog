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

#include <criterion/criterion.h>
#include <criterion/new/assert.h>

#include "syslog-ng.h"
#include "scratch-buffers.h"
#include "libtest/filterx-lib.h"
#include "apphook.h"
#include "logmsg/logmsg.h"
#include "logpipe.h"

#include "filterx/filterx-scope.h"
#include "filterx/filterx-variable.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "filterx/expr-variable.h"
#include "filterx/expr-assign.h"
#include "filterx/expr-literal.h"
#include "cfg.h"

#include <signal.h>

Test(filterx_scope, test_scope_on_heap)
{
  FilterXVariableHandle handles[] = {filterx_map_varname_to_handle("var", FX_VAR_DECLARED_FLOATING)};
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *s = filterx_scope_new(NULL, l);
  cr_assert(zero(ptr,
                 filterx_scope_lookup_variable(s, filterx_map_varname_to_handle("var", FX_VAR_DECLARED_FLOATING), 0)));
  filterx_scope_free(s);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_scope_stacking)
{
  FilterXVariableHandle handles[] = {filterx_map_varname_to_handle("var", FX_VAR_DECLARED_FLOATING)};
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *s = filterx_scope_new(NULL, l);

  FilterXVariableHandle var = filterx_map_varname_to_handle("var", FX_VAR_DECLARED_FLOATING);
  filterx_scope_register_variable(s, FX_VAR_DECLARED_FLOATING, var, 0);

  FilterXScope *s2 = filterx_scope_new(s, l);

  cr_assert(not(zero(ptr, filterx_scope_lookup_variable(s2, var, 0))));

  filterx_scope_free(s2);
  filterx_scope_free(s);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_scope_borrows_the_message_of_its_parent_until_one_is_set)
{
  LogMessage *msg = log_msg_new_empty();
  FilterXScope *parent = filterx_scope_new(NULL, NULL);
  filterx_scope_set_message(parent, msg);
  cr_assert(parent->owns_msg);

  FilterXScope *child = filterx_scope_new(parent, NULL);
  cr_assert(eq(ptr, child->msg, msg));
  cr_assert_not(child->owns_msg);

  /* the same message: nothing to update */
  filterx_scope_update_message(child, msg);
  cr_assert_not(child->owns_msg);

  /* the same message, but set explicitly: a reference of its own */
  filterx_scope_set_message(child, msg);
  cr_assert(eq(ptr, child->msg, msg));
  cr_assert(child->owns_msg);

  FilterXScope *other_child = filterx_scope_new(parent, NULL);
  LogMessage *other_msg = log_msg_new_empty();
  filterx_scope_update_message(other_child, other_msg);
  cr_assert(eq(ptr, other_child->msg, other_msg));
  cr_assert(other_child->owns_msg);
  log_msg_unref(other_msg);

  /* the parent first: only a reference keeps the message of a child alive then */
  filterx_scope_free(parent);
  log_msg_unref(msg);
  filterx_scope_free(other_child);
  filterx_scope_free(child);
}

Test(filterx_scope, test_scope_sync)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  FilterXVariableHandle handles[] = {filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED)};
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *s = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();

  filterx_scope_set_message(s, msg);

  FilterXVariableHandle var = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXVariable *v = filterx_scope_register_variable(s, FX_VAR_MESSAGE_TIED, var, 0);
  FilterXObject *o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(s, v, &o, TRUE);
  filterx_object_unref(o);

  filterx_scope_set_dirty(s);
  filterx_scope_sync(s, &msg, &path_options);

  LogMessageValueType type;
  const gchar *value = log_msg_get_value_with_type(msg, filterx_variable_get_nv_handle(v), NULL, &type);
  cr_assert(eq(int, type, LM_VT_BOOLEAN));
  cr_assert(eq(str, value, "true"));

  cr_assert(not(zero(ptr, filterx_scope_lookup_variable(s, var, 0))));
  log_msg_set_value_by_name(msg, "var", "newvalue", 0);
  cr_assert(zero(ptr, filterx_scope_lookup_variable(s, var, 0)));

  log_msg_unref(msg);
  filterx_scope_free(s);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_scope_sync_walks_parent_scopes_until_fork_point)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;

  FilterXVariableHandle handles[] = {filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED)};
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *s = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(s, msg);

  FilterXVariableHandle var = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXVariable *v = filterx_scope_register_variable(s, FX_VAR_MESSAGE_TIED, var, 0);
  FilterXObject *o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(s, v, &o, TRUE);
  filterx_object_unref(o);
  filterx_scope_set_dirty(s);

  FilterXScope *s2 = filterx_scope_new(s, l);
  filterx_scope_sync(s2, &msg, &path_options);

  LogMessageValueType type;
  const gchar *value = log_msg_get_value_with_type(msg, filterx_variable_get_nv_handle(v), NULL, &type);
  cr_assert(eq(int, type, LM_VT_BOOLEAN));
  cr_assert(eq(str, value, "true"));

  log_msg_unref(msg);
  filterx_scope_free(s2);
  filterx_scope_free(s);
  filterx_scope_variable_layout_free(l);
}

static gboolean
_assert_var_false(FilterXVariable *variable, gpointer user_data)
{
  cr_assert(not(filterx_boolean_get_value(variable->value)));
  return TRUE;
}

Test(filterx_scope, test_scope_foreach_variable_with_parent_scope)
{
  FilterXVariableHandle handles[] = {filterx_map_varname_to_handle("var", FX_VAR_DECLARED_FLOATING)};
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *s = filterx_scope_new(NULL, l);

  FilterXVariableHandle var = filterx_map_varname_to_handle("var", FX_VAR_DECLARED_FLOATING);
  FilterXVariable *v = filterx_scope_register_variable(s, FX_VAR_DECLARED_FLOATING, var, 0);
  FilterXObject *o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(s, v, &o, TRUE);
  filterx_object_unref(o);

  FilterXScope *s2 = filterx_scope_new(s, l);

  v = filterx_scope_register_variable(s2, FX_VAR_DECLARED_FLOATING, var, 0);
  o = filterx_boolean_new(FALSE);
  filterx_scope_set_variable(s, v, &o, TRUE);
  filterx_object_unref(o);

  cr_assert(filterx_scope_foreach_variable_readonly(s2, _assert_var_false, NULL));

  filterx_scope_free(s2);
  filterx_scope_free(s);
  filterx_scope_variable_layout_free(l);
}

static gboolean
_count_foreach_calls(FilterXVariable *variable, gpointer user_data)
{
  (*(gint *) user_data)++;
  return TRUE;
}

Test(filterx_scope, test_scope_foreach_variable_hides_the_variable_of_a_parent_scope_that_was_unset)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("var", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = filterx_scope_new(NULL, l);
  FilterXVariable *v = filterx_scope_register_variable(parent, FX_VAR_DECLARED_FLOATING, handle, 0);
  FilterXObject *o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(parent, v, &o, TRUE);
  filterx_object_unref(o);

  /* a branch gets a copy, the parent keeps the original for the others */
  filterx_scope_mark_fork_point(parent);
  FilterXScope *branch = filterx_scope_new(parent, l);
  filterx_scope_unset_variable(branch, filterx_scope_lookup_variable(branch, handle, 0));

  gint num_variables = 0;
  cr_assert(filterx_scope_foreach_variable_readonly(branch, _count_foreach_calls, &num_variables));
  cr_assert(eq(int, num_variables, 0));

  cr_assert(filterx_scope_foreach_variable_readonly(parent, _count_foreach_calls, &num_variables));
  cr_assert(eq(int, num_variables, 1));

  filterx_scope_free(branch);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
}

static FilterXObject *
_snapshot_value_by_ref(FilterXObject *value)
{
  return filterx_object_ref(value);
}

typedef struct _DupCheckState
{
  FilterXVariableHandle msg_tied_handle;
  FilterXVariableHandle floating_handle;
  gint num_variables_seen;
  gboolean msg_tied_seen;
  gboolean floating_seen;
} DupCheckState;

static gboolean
_check_dup_variable(FilterXVariable *variable, gpointer user_data)
{
  DupCheckState *state = (DupCheckState *) user_data;

  state->num_variables_seen++;
  if (variable->handle == state->msg_tied_handle)
    {
      state->msg_tied_seen = TRUE;
      cr_assert(filterx_boolean_get_value(variable->value));
    }
  else if (variable->handle == state->floating_handle)
    {
      state->floating_seen = TRUE;
      cr_assert_not(filterx_boolean_get_value(variable->value));
    }
  else
    cr_fail("unexpected variable in duplicated scope");

  return TRUE;
}

/* what filterx_eval_context_dup() does before filterx_scope_dup() */
static void
_sync_before_dup(FilterXScope *scope, LogMessage **pmsg)
{
  for (FilterXScope *s = scope; s; s = s->parent_scope)
    filterx_scope_set_dirty(s);
  filterx_scope_sync(scope, pmsg, NULL);
}

static void
_assert_dup_message_value(FilterXScope *dup, FilterXVariableHandle handle, const gchar *expected)
{
  LogMessageValueType type;
  const gchar *value = log_msg_get_value_if_set_with_type(dup->msg, filterx_variable_handle_to_nv_handle(handle),
                                                          NULL, &type);
  cr_assert_not_null(value);
  cr_assert_str_eq(value, expected);
}

Test(filterx_scope, test_scope_dup_flattens_parent_chain_into_an_independent_copy)
{
  FilterXVariableHandle msg_tied_handle = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle floating_handle = filterx_map_varname_to_handle("floatvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { msg_tied_handle, floating_handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(parent, msg);

  FilterXVariable *v = filterx_scope_register_variable(parent, FX_VAR_MESSAGE_TIED, msg_tied_handle, 0);
  FilterXObject *o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(parent, v, &o, TRUE);
  filterx_object_unref(o);

  v = filterx_scope_register_variable(parent, FX_VAR_DECLARED_FLOATING, floating_handle, 1);
  o = filterx_boolean_new(FALSE);
  filterx_scope_set_variable(parent, v, &o, TRUE);
  filterx_object_unref(o);

  /* child never touches either variable directly, they only live in the parent scope */
  FilterXScope *child = filterx_scope_new(parent, l);

  _sync_before_dup(child, &msg);
  FilterXScope *dup = filterx_scope_dup(child, _snapshot_value_by_ref);

  /* tear down the originals: the dup must be fully independent of them */
  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);

  DupCheckState state =
  {
    .msg_tied_handle = msg_tied_handle,
    .floating_handle = floating_handle,
  };
  cr_assert(filterx_scope_foreach_variable_readonly(dup, _check_dup_variable, &state));
  cr_assert_eq(state.num_variables_seen, 1);
  /* the message-tied variable was synced before the dup: it is in the message of the duplicate */
  cr_assert_not(state.msg_tied_seen);
  cr_assert(state.floating_seen);
  _assert_dup_message_value(dup, msg_tied_handle, "true");

  filterx_scope_free(dup);
}

Test(filterx_scope, test_scope_dup_of_an_unsynced_message_tied_variable_is_a_caller_bug, .signal = SIGABRT)
{
  FilterXVariableHandle msg_tied_handle = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(&msg_tied_handle, 1);

  FilterXScope *scope = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(scope, msg);

  FilterXVariable *v = filterx_scope_register_variable(scope, FX_VAR_MESSAGE_TIED, msg_tied_handle, 0);
  FilterXObject *o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(scope, v, &o, TRUE);
  filterx_object_unref(o);

  /* no sync: the assignment would be lost */
  filterx_scope_dup(scope, _snapshot_value_by_ref);
}

typedef struct _AncestorDupCheckState
{
  FilterXVariableHandle msg_tied_handle;
  FilterXVariableHandle declared_handle;
  FilterXVariableHandle plain_handle;
  gint num_variables_seen;
  gboolean msg_tied_seen;
  gboolean declared_seen;
} AncestorDupCheckState;

static gboolean
_check_ancestor_dup_variable(FilterXVariable *variable, gpointer user_data)
{
  AncestorDupCheckState *state = (AncestorDupCheckState *) user_data;

  state->num_variables_seen++;
  cr_assert_neq(variable->handle, state->plain_handle,
                "a plain (undeclared) floating variable must not survive scope duplication");

  if (variable->handle == state->msg_tied_handle)
    state->msg_tied_seen = TRUE;
  else if (variable->handle == state->declared_handle)
    state->declared_seen = TRUE;

  return TRUE;
}

Test(filterx_scope, test_scope_dup_splits_into_own_and_flattened_ancestor_scopes)
{
  FilterXVariableHandle msg_tied_handle = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle declared_handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle plain_handle = filterx_map_varname_to_handle("plainvar", FX_VAR_FLOATING);
  FilterXVariableHandle parent_handles[] = { msg_tied_handle, declared_handle, plain_handle };
  FilterXScopeVariableLayout *parent_layout =
    filterx_scope_variable_layout_new_from_handles(parent_handles, G_N_ELEMENTS(parent_handles));

  FilterXScope *parent = filterx_scope_new(NULL, parent_layout);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(parent, msg);

  FilterXVariable *v = filterx_scope_register_variable(parent, FX_VAR_MESSAGE_TIED, msg_tied_handle, 0);
  FilterXObject *o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(parent, v, &o, TRUE);
  filterx_object_unref(o);

  v = filterx_scope_register_variable(parent, FX_VAR_DECLARED_FLOATING, declared_handle, 1);
  o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(parent, v, &o, TRUE);
  filterx_object_unref(o);

  v = filterx_scope_register_variable(parent, FX_VAR_FLOATING, plain_handle, 2);
  o = filterx_boolean_new(TRUE);
  filterx_scope_set_variable(parent, v, &o, TRUE);
  filterx_object_unref(o);

  FilterXVariableHandle own_handle = filterx_map_varname_to_handle("ownvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle child_handles[] = { own_handle };
  FilterXScopeVariableLayout *child_layout =
    filterx_scope_variable_layout_new_from_handles(child_handles, G_N_ELEMENTS(child_handles));
  FilterXScope *child = filterx_scope_new(parent, child_layout);

  _sync_before_dup(child, &msg);
  FilterXScope *dup = filterx_scope_dup(child, _snapshot_value_by_ref);

  /* tear down the originals: the dup must be fully independent of them */
  filterx_scope_free(child);
  filterx_scope_variable_layout_free(child_layout);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(parent_layout);
  log_msg_unref(msg);

  /* the "own" scope keeps @child's exact layout (a single slot) */
  cr_assert_eq(dup->layout->num_variables, 1);

  /* the inherited variables live in a separate ancestor scope */
  cr_assert_not_null(dup->parent_scope);
  /* the same message, each with a reference of its own */
  cr_assert(eq(ptr, dup->msg, dup->parent_scope->msg));
  cr_assert(dup->owns_msg);
  cr_assert(dup->parent_scope->owns_msg);

  AncestorDupCheckState state =
  {
    .msg_tied_handle = msg_tied_handle,
    .declared_handle = declared_handle,
    .plain_handle = plain_handle,
  };
  cr_assert(filterx_scope_foreach_variable_readonly(dup, _check_ancestor_dup_variable, &state));
  cr_assert_eq(state.num_variables_seen, 1);
  /* the message-tied variable was synced before the dup: it is in the message of the duplicate */
  cr_assert_not(state.msg_tied_seen);
  cr_assert(state.declared_seen);
  _assert_dup_message_value(dup, msg_tied_handle, "true");

  filterx_scope_free(dup);
}

static void
_set_string_variable(FilterXScope *scope, FilterXVariableHandle handle, gint idx, const gchar *value)
{
  FilterXVariable *v = filterx_scope_register_variable(scope, FX_VAR_DECLARED_FLOATING, handle, idx);
  FilterXObject *o = filterx_string_new(value, -1);
  filterx_scope_set_variable(scope, v, &o, TRUE);
  filterx_object_unref(o);
}

/* a live lookup stops at the first scope where the slot is in use, even if
 * the variable there has no value: so does the duplicate */
Test(filterx_scope, test_scope_dup_does_not_bring_back_a_variable_unset_in_its_own_scope)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(&handle, 1);

  FilterXScope *parent = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(parent, msg);
  _set_string_variable(parent, handle, 0, "old");
  filterx_scope_mark_fork_point(parent);

  /* pulled across the fork point: a copy, the parent keeps its value */
  FilterXScope *child = filterx_scope_new(parent, l);
  FilterXVariable *v = filterx_scope_lookup_variable(child, handle, 0);
  cr_assert_not_null(v);
  filterx_scope_unset_variable(child, v);
  cr_assert_null(filterx_scope_lookup_variable(child, handle, 0)->value);

  _sync_before_dup(child, &msg);
  FilterXScope *dup = filterx_scope_dup(child, _snapshot_value_by_ref);

  v = filterx_scope_lookup_variable(dup, handle, 0);
  cr_assert(v == NULL || v->value == NULL, "the duplicate brought back a variable unset in its own scope");

  filterx_scope_free(dup);
  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);
}

/* two ancestors hold the same declared variable: the nearer one wins */
Test(filterx_scope, test_scope_dup_takes_a_variable_from_the_nearest_ancestor)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(&handle, 1);

  FilterXScope *grandparent = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(grandparent, msg);
  _set_string_variable(grandparent, handle, 0, "far");

  FilterXScope *parent = filterx_scope_new(grandparent, l);
  _set_string_variable(parent, handle, 0, "near");

  /* the child never touches the variable */
  FilterXScope *child = filterx_scope_new(parent, l);

  _sync_before_dup(child, &msg);
  FilterXScope *dup = filterx_scope_dup(child, _snapshot_value_by_ref);

  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_free(grandparent);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);

  /* one ancestor scope, holding the variable once */
  cr_assert_not_null(dup->parent_scope);
  cr_assert_null(dup->parent_scope->parent_scope);
  cr_assert_eq(dup->parent_scope->layout->num_variables, 1);

  FilterXVariable *v = filterx_scope_lookup_variable(dup, handle, 0);
  cr_assert_not_null(v);
  assert_object_str_equals(v->value, "near");

  filterx_scope_free(dup);
}

/* a block that declares no variables runs in a scope without a layout */
Test(filterx_scope, test_scope_dup_of_a_scope_without_a_layout)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(&handle, 1);

  FilterXScope *parent = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(parent, msg);
  _set_string_variable(parent, handle, 0, "in-the-parent");

  FilterXScope *child = filterx_scope_new(parent, NULL);

  _sync_before_dup(child, &msg);
  FilterXScope *dup = filterx_scope_dup(child, _snapshot_value_by_ref);

  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);

  cr_assert_not_null(dup->parent_scope);
  FilterXVariable *v = filterx_scope_lookup_variable(dup->parent_scope, handle, 0);
  cr_assert_not_null(v);
  assert_object_str_equals(v->value, "in-the-parent");

  filterx_scope_free(dup);
}

static FilterXScope *
_new_scope_with_declared_variable(FilterXScopeVariableLayout *layout, FilterXVariableHandle handle, gint64 value)
{
  FilterXScope *scope = filterx_scope_new(NULL, layout);
  FilterXVariable *v = filterx_scope_register_variable(scope, FX_VAR_DECLARED_FLOATING, handle, 0);
  FilterXObject *o = filterx_integer_new(value);
  filterx_scope_set_variable(scope, v, &o, TRUE);
  filterx_object_unref(o);
  return scope;
}

static void
_eval_assignment(GlobalConfig *cfg, FilterXExpr *lhs, gint64 value)
{
  filterx_variable_expr_set_scope_var_idx(lhs, 0);
  FilterXExpr *assign = filterx_assign_new(lhs, filterx_literal_new(filterx_integer_new(value)));

  cr_assert(filterx_expr_init(assign, cfg));
  FilterXObject *result = filterx_expr_eval(assign);
  cr_assert_not_null(result);
  filterx_object_unref(result);
  filterx_expr_deinit(assign, cfg);
  filterx_expr_unref(assign);
}

static void
_assert_variable_value(FilterXVariable *v, gint64 expected)
{
  gint64 value;

  cr_assert_not_null(v);
  cr_assert(filterx_integer_unwrap(filterx_variable_get_value(v), &value));
  cr_assert_eq(value, expected);
}

Test(filterx_scope, test_declare_shadows_the_variable_of_the_parent_scope)
{
  GlobalConfig *cfg = cfg_new_snippet();
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_scope_with_declared_variable(l, handle, 1);
  set_libtest_filterx_scope(filterx_scope_new(parent, l));

  FilterXExpr *lhs = filterx_floating_variable_expr_new("declaredvar");
  filterx_variable_expr_declare(lhs, cfg);
  _eval_assignment(cfg, lhs, 2);

  FilterXScope *child = filterx_eval_get_scope();
  FilterXVariable *v = filterx_scope_lookup_own_variable(child, 0);
  cr_assert(filterx_variable_is_declared(v));
  _assert_variable_value(v, 2);

  /* the parent keeps its own value, the child shadows it */
  _assert_variable_value(filterx_scope_lookup_own_variable(parent, 0), 1);

  FilterXScope *grandchild = filterx_scope_new(child, l);
  _assert_variable_value(filterx_scope_lookup_variable(grandchild, handle, 0), 2);
  filterx_scope_free(grandchild);

  set_libtest_filterx_scope(filterx_scope_new(NULL, NULL));
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
  cfg_free(cfg);
}

Test(filterx_scope, test_plain_assignment_keeps_a_variable_declared_by_a_parent_scope_declared)
{
  GlobalConfig *cfg = cfg_new_snippet();
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  /* the declare statement of an earlier block */
  FilterXExpr *declaration = filterx_floating_variable_expr_new("declaredvar");
  filterx_variable_expr_declare(declaration, cfg);
  filterx_expr_unref(declaration);

  FilterXScope *parent = _new_scope_with_declared_variable(l, handle, 1);
  set_libtest_filterx_scope(filterx_scope_new(parent, l));

  _eval_assignment(cfg, filterx_floating_variable_expr_new("declaredvar"), 2);

  FilterXVariable *v = filterx_scope_lookup_own_variable(filterx_eval_get_scope(), 0);
  cr_assert(filterx_variable_is_declared(v));
  _assert_variable_value(v, 2);

  set_libtest_filterx_scope(filterx_scope_new(NULL, NULL));
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
  cfg_free(cfg);
}

Test(filterx_scope, test_plain_assignment_across_a_fork_point_leaves_the_parent_scope_alone)
{
  GlobalConfig *cfg = cfg_new_snippet();
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXExpr *declaration = filterx_floating_variable_expr_new("declaredvar");
  filterx_variable_expr_declare(declaration, cfg);
  filterx_expr_unref(declaration);

  FilterXScope *parent = _new_scope_with_declared_variable(l, handle, 1);
  filterx_scope_mark_fork_point(parent);
  set_libtest_filterx_scope(filterx_scope_new(parent, l));

  _eval_assignment(cfg, filterx_floating_variable_expr_new("declaredvar"), 2);

  FilterXVariable *v = filterx_scope_lookup_own_variable(filterx_eval_get_scope(), 0);
  cr_assert(filterx_variable_is_declared(v));
  _assert_variable_value(v, 2);
  _assert_variable_value(filterx_scope_lookup_own_variable(parent, 0), 1);

  set_libtest_filterx_scope(filterx_scope_new(NULL, NULL));
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
  cfg_free(cfg);
}

Test(filterx_scope, test_lookup_for_overwrite_does_not_copy_the_value_across_a_fork_point)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_scope_with_declared_variable(l, handle, 1);
  filterx_scope_mark_fork_point(parent);
  FilterXScope *child = filterx_scope_new(parent, l);

  FilterXVariable *v = filterx_scope_lookup_variable_for_overwrite(child, handle, 0);
  cr_assert_not_null(v);
  cr_assert(filterx_variable_is_declared(v));
  cr_assert_null(filterx_variable_borrow_value(v));
  _assert_variable_value(filterx_scope_lookup_own_variable(parent, 0), 1);

  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_plain_assignment_of_an_undeclared_variable_registers_a_floating_one)
{
  GlobalConfig *cfg = cfg_new_snippet();
  FilterXVariableHandle handle = filterx_map_varname_to_handle("plainvar", FX_VAR_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = filterx_scope_new(NULL, l);
  FilterXVariable *pv = filterx_scope_register_variable(parent, FX_VAR_FLOATING, handle, 0);
  FilterXObject *o = filterx_integer_new(1);
  filterx_scope_set_variable(parent, pv, &o, TRUE);
  filterx_object_unref(o);
  set_libtest_filterx_scope(filterx_scope_new(parent, l));

  _eval_assignment(cfg, filterx_floating_variable_expr_new("plainvar"), 2);

  FilterXVariable *v = filterx_scope_lookup_own_variable(filterx_eval_get_scope(), 0);
  cr_assert_not(filterx_variable_is_declared(v));
  _assert_variable_value(v, 2);

  set_libtest_filterx_scope(filterx_scope_new(NULL, NULL));
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(l);
  cfg_free(cfg);
}

/* @value has to be outside of the integer cache: the cached objects are
 * preserved, their ref_cnt never changes */
static FilterXScope *
_new_owner_scope(FilterXScopeVariableLayout *layout, FilterXVariableHandle handle, gint64 value)
{
  cr_assert(value > FILTERX_INTEGER_CACHE_MAX);

  FilterXScope *scope = filterx_scope_new(NULL, layout);
  FilterXVariable *v = filterx_scope_register_variable(scope, FX_VAR_DECLARED_FLOATING, handle, 0);
  FilterXObject *o = filterx_integer_new(value);
  filterx_scope_set_variable(scope, v, &o, TRUE);
  filterx_object_unref(o);
  return scope;
}

/* without looking at the parent scopes */
static FilterXVariable *
_get_first_slot(FilterXScope *scope)
{
  return scope->variables[0].variable_type ? &scope->variables[0] : NULL;
}

static void
_assert_integer_variable(FilterXVariable *v, gint64 expected)
{
  FilterXObject *o = filterx_variable_borrow_value(v);
  gint64 value;

  cr_assert_not_null(o);
  cr_assert(filterx_integer_unwrap(o, &value));
  cr_assert_eq(value, expected);
}

static FilterXScopeVariableLayout *
_new_read_only_layout(FilterXVariableHandle *handles, gsize n)
{
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, n);
  l->read_only = TRUE;
  return l;
}

Test(filterx_scope, test_read_only_scope_borrows_the_variable_of_its_parent_even_across_a_fork_point)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_owner_scope(l, handle, 1001);
  filterx_scope_mark_fork_point(parent);
  FilterXObject *value = filterx_variable_borrow_value(_get_first_slot(parent));
  guint32 ref_cnt = value->ref_cnt;

  FilterXScope *child = filterx_scope_new(parent, rol);
  FilterXVariable *v = filterx_scope_lookup_variable(child, handle, 0);

  /* neither copied nor moved, and no reference of its own */
  cr_assert(eq(ptr, filterx_variable_borrow_value(v), value));
  cr_assert(eq(u32, value->ref_cnt, ref_cnt));
  cr_assert(eq(ptr, filterx_variable_borrow_value(_get_first_slot(parent)), value));
  cr_assert(eq(ptr, filterx_variable_borrow_value(filterx_scope_lookup_variable(child, handle, 0)), value));

  filterx_scope_free(child);
  cr_assert(eq(u32, value->ref_cnt, ref_cnt));
  _assert_integer_variable(_get_first_slot(parent), 1001);

  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_scopes_below_a_read_only_scope_take_the_variable_from_its_owner)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_owner_scope(l, handle, 1001);
  FilterXObject *value = filterx_variable_borrow_value(_get_first_slot(parent));
  FilterXScope *child = filterx_scope_new(parent, rol);
  cr_assert_not_null(filterx_scope_lookup_variable(child, handle, 0));

  FilterXScope *grandchild = filterx_scope_new(child, l);
  FilterXVariable *v = filterx_scope_lookup_variable(grandchild, handle, 0);

  /* moved from the owner, the borrowed slot in between is skipped */
  cr_assert(eq(ptr, filterx_variable_borrow_value(v), value));
  cr_assert_null(_get_first_slot(parent));
  _assert_integer_variable(v, 1001);

  filterx_scope_free(grandchild);
  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

/* a read-only block sets a variable too: it stores the unmarshalled form of
 * a message value, see filterx_expr_make_typed_object() */
Test(filterx_scope, test_setting_a_borrowed_variable_moves_it_from_its_owner)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_owner_scope(l, handle, 1001);
  FilterXObject *value = filterx_object_ref(filterx_variable_borrow_value(_get_first_slot(parent)));
  guint32 ref_cnt = value->ref_cnt;
  FilterXScope *child = filterx_scope_new(parent, rol);
  FilterXVariable *v = filterx_scope_lookup_variable(child, handle, 0);
  cr_assert(v->borrowed);

  FilterXObject *o = filterx_integer_new(1002);
  filterx_scope_set_variable(child, v, &o, FALSE);
  filterx_object_unref(o);

  /* as if a block that writes had pulled it: the path has one variable, and the child owns it */
  cr_assert_not(v->borrowed);
  _assert_integer_variable(filterx_scope_lookup_variable(child, handle, 0), 1002);
  cr_assert_null(_get_first_slot(parent));
  cr_assert(eq(u32, parent->variables_used, 0));
  cr_assert(eq(u32, child->variables_used, 1));
  /* the reference of the parent moved to the child, which released it along with the old value */
  cr_assert(eq(u32, value->ref_cnt, ref_cnt - 1));

  filterx_scope_free(child);
  filterx_scope_free(parent);
  cr_assert(eq(u32, value->ref_cnt, ref_cnt - 1));
  filterx_object_unref(value);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_setting_a_borrowed_variable_across_a_fork_point_leaves_its_owner_alone)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_owner_scope(l, handle, 1001);
  filterx_scope_mark_fork_point(parent);
  FilterXObject *value = filterx_variable_borrow_value(_get_first_slot(parent));
  guint32 ref_cnt = value->ref_cnt;
  FilterXScope *child = filterx_scope_new(parent, rol);
  FilterXVariable *v = filterx_scope_lookup_variable(child, handle, 0);
  cr_assert(v->borrowed);

  FilterXObject *o = filterx_integer_new(1002);
  filterx_scope_set_variable(child, v, &o, FALSE);
  filterx_object_unref(o);

  /* the other branches need the variable of the parent */
  cr_assert_not(v->borrowed);
  _assert_integer_variable(filterx_scope_lookup_variable(child, handle, 0), 1002);
  _assert_integer_variable(_get_first_slot(parent), 1001);
  cr_assert(eq(u32, parent->variables_used, 1));
  cr_assert(eq(u32, child->variables_used, 1));
  cr_assert(eq(u32, value->ref_cnt, ref_cnt));

  filterx_scope_free(child);
  cr_assert(eq(u32, value->ref_cnt, ref_cnt));
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_lookup_skips_the_scopes_that_own_no_variable)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *owner = _new_owner_scope(l, handle, 1001);
  FilterXScope *unused = filterx_scope_new(owner, l);
  FilterXScope *borrower = filterx_scope_new(unused, rol);
  cr_assert(eq(ptr, borrower->lookup_parent, owner));
  cr_assert_not_null(filterx_scope_lookup_variable(borrower, handle, 0));

  FilterXScope *taker = filterx_scope_new(borrower, l);
  cr_assert(eq(ptr, taker->lookup_parent, owner));
  _assert_integer_variable(filterx_scope_lookup_variable(taker, handle, 0), 1001);

  /* the variable moved to taker, nothing is left above */
  FilterXScope *last = filterx_scope_new(taker, l);
  cr_assert(eq(ptr, last->lookup_parent, taker));
  _assert_integer_variable(filterx_scope_lookup_variable(last, handle, 0), 1001);
  FilterXScope *below_last = filterx_scope_new(last, l);
  cr_assert(eq(ptr, below_last->lookup_parent, last));
  FilterXScope *next_to_taker = filterx_scope_new(borrower, l);
  cr_assert_null(next_to_taker->lookup_parent);

  filterx_scope_free(next_to_taker);
  filterx_scope_free(below_last);
  filterx_scope_free(last);
  filterx_scope_free(taker);
  filterx_scope_free(borrower);
  filterx_scope_free(unused);
  filterx_scope_free(owner);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_lookup_does_not_skip_a_fork_point_that_owns_no_variable)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *owner = _new_owner_scope(l, handle, 1001);
  FilterXScope *fork_point = filterx_scope_new(owner, l);
  filterx_scope_mark_fork_point(fork_point);

  /* copied, not moved: the other branches need it too */
  FilterXScope *branch = filterx_scope_new(fork_point, l);
  _assert_integer_variable(filterx_scope_lookup_variable(branch, handle, 0), 1001);
  _assert_integer_variable(_get_first_slot(owner), 1001);

  filterx_scope_free(branch);
  filterx_scope_free(fork_point);
  filterx_scope_free(owner);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_lookup_finds_a_borrowed_variable_that_was_set)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *owner = _new_owner_scope(l, handle, 1001);
  FilterXScope *borrower = filterx_scope_new(owner, rol);
  FilterXVariable *v = filterx_scope_lookup_variable(borrower, handle, 0);
  FilterXObject *o = filterx_integer_new(1002);
  filterx_scope_set_variable(borrower, v, &o, FALSE);
  filterx_object_unref(o);

  FilterXScope *child = filterx_scope_new(borrower, l);
  cr_assert(eq(ptr, child->lookup_parent, borrower));
  _assert_integer_variable(filterx_scope_lookup_variable(child, handle, 0), 1002);

  filterx_scope_free(child);
  filterx_scope_free(borrower);
  filterx_scope_free(owner);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_registering_a_stale_variable_again_counts_it_once)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  FilterXScope *scope = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(scope, msg);
  cr_assert(eq(u32, scope->variables_used, 0));
  filterx_scope_register_variable(scope, FX_VAR_MESSAGE_TIED, handle, 0);
  cr_assert(eq(u32, scope->variables_used, 1));

  /* the message was changed behind the scope: its variable is stale */
  log_msg_set_value(msg, filterx_variable_handle_to_nv_handle(handle), "value", -1);
  cr_assert_null(filterx_scope_lookup_variable(scope, handle, 0));

  FilterXVariable *v = filterx_scope_register_variable(scope, FX_VAR_MESSAGE_TIED, handle, 0);
  cr_assert(filterx_variable_is_set(v));
  cr_assert(eq(u32, scope->variables_used, 1));

  filterx_scope_free(scope);
  log_msg_unref(msg);
  filterx_scope_variable_layout_free(l);
}

static void
_set_message_tied_string_variable(FilterXScope *scope, FilterXVariable *v, const gchar *value)
{
  FilterXObject *o = filterx_string_new(value, -1);
  filterx_scope_set_variable(scope, v, &o, TRUE);
  filterx_object_unref(o);
}

static void
_assert_message_value(LogMessage *msg, FilterXVariableHandle handle, const gchar *expected)
{
  gssize len;
  const gchar *value = log_msg_get_value_if_set(msg, filterx_variable_handle_to_nv_handle(handle), &len);

  cr_assert_not_null(value);
  cr_assert(eq(str, value, expected));
}

Test(filterx_scope, test_scope_sync_from_a_read_only_scope_writes_the_variables_of_their_owner)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  FilterXVariableHandle msg_tied_handle = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle declared_handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { declared_handle, msg_tied_handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  /* the message-tied variables are in the first slots */
  FilterXScope *owner = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(owner, msg);
  FilterXVariable *owner_variable = filterx_scope_register_variable(owner, FX_VAR_MESSAGE_TIED, msg_tied_handle, 0);
  _set_message_tied_string_variable(owner, owner_variable, "changed");
  FilterXObject *value = filterx_variable_borrow_value(owner_variable);
  guint32 ref_cnt = value->ref_cnt;
  _set_string_variable(owner, declared_handle, 1, "declared");
  filterx_scope_set_dirty(owner);

  FilterXScope *reader = filterx_scope_new(owner, rol);
  cr_assert(filterx_scope_lookup_variable(reader, msg_tied_handle, 0)->borrowed);
  cr_assert(filterx_scope_lookup_variable(reader, declared_handle, 1)->borrowed);
  cr_assert(eq(u32, reader->variables_used, 0));

  filterx_scope_sync(reader, &msg, &path_options);

  _assert_message_value(msg, msg_tied_handle, "changed");
  cr_assert_not(filterx_variable_is_assigned(owner_variable));
  cr_assert(eq(ptr, filterx_variable_borrow_value(owner_variable), value));
  cr_assert(eq(u32, value->ref_cnt, ref_cnt));

  /* the sync changed the generation of the message: what the reader borrowed is stale,
   * it gets the variable from the message again, without releasing the value it never owned */
  cr_assert_null(filterx_scope_lookup_variable(reader, msg_tied_handle, 0));
  FilterXVariable *v = filterx_scope_register_variable(reader, FX_VAR_MESSAGE_TIED, msg_tied_handle, 0);
  cr_assert_not(v->borrowed);
  cr_assert(filterx_variable_is_set(v));
  cr_assert(eq(u32, value->ref_cnt, ref_cnt));
  cr_assert(filterx_scope_lookup_variable(reader, declared_handle, 1)->borrowed);
  /* the one it owns now */
  cr_assert(eq(u32, reader->variables_used, 1));

  filterx_scope_free(reader);
  cr_assert(eq(u32, value->ref_cnt, ref_cnt));
  filterx_scope_free(owner);
  log_msg_unref(msg);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

/* The variable is on the path once, even though the read-only block in the
 * middle set it.  The sync writes the variables of the parent scopes after
 * those of the scope it starts from: a second one, left with its first
 * owner, would overwrite the change of the last block in the message. */
Test(filterx_scope, test_scope_sync_writes_the_last_value_of_a_variable_that_a_read_only_scope_set)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  FilterXVariableHandle handle = filterx_map_varname_to_handle("$var", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *owner = filterx_scope_new(NULL, l);
  LogMessage *msg = log_msg_new_empty();
  filterx_scope_set_message(owner, msg);
  FilterXVariable *v = filterx_scope_register_variable(owner, FX_VAR_MESSAGE_TIED, handle, 0);
  _set_message_tied_string_variable(owner, v, "assigned");
  filterx_scope_set_dirty(owner);

  /* stores the unmarshalled form of the value: this keeps the assigned flag */
  FilterXScope *reader = filterx_scope_new(owner, rol);
  v = filterx_scope_lookup_variable(reader, handle, 0);
  cr_assert(v->borrowed);
  FilterXObject *o = filterx_string_new("unmarshalled", -1);
  filterx_scope_set_variable(reader, v, &o, filterx_variable_is_assigned(v));
  filterx_object_unref(o);

  FilterXScope *writer = filterx_scope_new(reader, l);
  v = filterx_scope_lookup_variable(writer, handle, 0);
  cr_assert_not_null(v);
  _set_message_tied_string_variable(writer, v, "changed");

  filterx_scope_sync(writer, &msg, &path_options);
  _assert_message_value(msg, handle, "changed");

  filterx_scope_free(writer);
  filterx_scope_free(reader);
  filterx_scope_free(owner);
  log_msg_unref(msg);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

static gint num_snapshots;

static FilterXObject *
_count_snapshot_value(FilterXObject *value)
{
  num_snapshots++;
  return filterx_object_ref(value);
}

Test(filterx_scope, test_scope_dup_takes_a_borrowed_variable_from_its_owner)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_owner_scope(l, handle, 1001);
  FilterXScope *child = filterx_scope_new(parent, rol);
  cr_assert(filterx_scope_lookup_variable(child, handle, 0)->borrowed);

  num_snapshots = 0;
  FilterXScope *dup = filterx_scope_dup(child, _count_snapshot_value);

  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);

  /* once, in the ancestor part: the child had no variable of its own */
  cr_assert(eq(int, num_snapshots, 1));
  cr_assert_null(_get_first_slot(dup));
  cr_assert_not_null(dup->parent_scope);
  _assert_integer_variable(_get_first_slot(dup->parent_scope), 1001);
  _assert_integer_variable(filterx_scope_lookup_variable(dup, handle, 0), 1001);

  filterx_scope_free(dup);
}

Test(filterx_scope, test_layout_has_the_message_tied_variables_in_its_first_slots)
{
  FilterXVariableHandle handles[] =
  {
    filterx_map_varname_to_handle("floating1", FX_VAR_FLOATING),
    filterx_map_varname_to_handle("$tied1", FX_VAR_MESSAGE_TIED),
    filterx_map_varname_to_handle("declared1", FX_VAR_DECLARED_FLOATING),
    filterx_map_varname_to_handle("$tied2", FX_VAR_MESSAGE_TIED),
  };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  cr_assert(eq(u32, l->num_message_tied, 2));
  cr_assert(ge(sz, filterx_scope_variable_layout_get_index(l, handles[0]), 2));
  cr_assert(lt(sz, filterx_scope_variable_layout_get_index(l, handles[1]), 2));
  cr_assert(ge(sz, filterx_scope_variable_layout_get_index(l, handles[2]), 2));
  cr_assert(lt(sz, filterx_scope_variable_layout_get_index(l, handles[3]), 2));

  filterx_scope_variable_layout_free(l);
}

static void
setup(void)
{
  app_startup();
  init_libtest_filterx();
}

static void
teardown(void)
{
  scratch_buffers_explicit_gc();
  deinit_libtest_filterx();
  app_shutdown();
}

TestSuite(filterx_scope, .init = setup, .fini = teardown);
