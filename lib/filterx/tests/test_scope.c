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

  FilterXScope *parent = _new_scope_with_declared_variable(l, handle, 1);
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
  _assert_integer_variable(_get_first_slot(parent), 1);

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

  FilterXScope *parent = _new_scope_with_declared_variable(l, handle, 1);
  FilterXObject *value = filterx_variable_borrow_value(_get_first_slot(parent));
  FilterXScope *child = filterx_scope_new(parent, rol);
  cr_assert_not_null(filterx_scope_lookup_variable(child, handle, 0));

  FilterXScope *grandchild = filterx_scope_new(child, l);
  FilterXVariable *v = filterx_scope_lookup_variable(grandchild, handle, 0);

  /* moved from the owner, the borrowed slot in between is skipped */
  cr_assert(eq(ptr, filterx_variable_borrow_value(v), value));
  cr_assert_null(_get_first_slot(parent));
  _assert_integer_variable(v, 1);

  filterx_scope_free(grandchild);
  filterx_scope_free(child);
  filterx_scope_free(parent);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
}

Test(filterx_scope, test_setting_a_borrowed_variable_takes_it_over_and_leaves_the_parent_alone)
{
  FilterXVariableHandle handle = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { handle };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));
  FilterXScopeVariableLayout *rol = _new_read_only_layout(handles, G_N_ELEMENTS(handles));

  FilterXScope *parent = _new_scope_with_declared_variable(l, handle, 1);
  FilterXObject *value = filterx_variable_borrow_value(_get_first_slot(parent));
  guint32 ref_cnt = value->ref_cnt;
  FilterXScope *child = filterx_scope_new(parent, rol);
  FilterXVariable *v = filterx_scope_lookup_variable(child, handle, 0);

  FilterXObject *o = filterx_integer_new(2);
  filterx_scope_set_variable(child, v, &o, FALSE);
  filterx_object_unref(o);

  _assert_integer_variable(filterx_scope_lookup_variable(child, handle, 0), 2);
  _assert_integer_variable(_get_first_slot(parent), 1);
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

  FilterXScope *owner = _new_scope_with_declared_variable(l, handle, 1);
  FilterXScope *unused = filterx_scope_new(owner, l);
  FilterXScope *borrower = filterx_scope_new(unused, rol);
  cr_assert(eq(ptr, borrower->lookup_parent, owner));
  cr_assert_not_null(filterx_scope_lookup_variable(borrower, handle, 0));

  FilterXScope *taker = filterx_scope_new(borrower, l);
  cr_assert(eq(ptr, taker->lookup_parent, owner));
  _assert_integer_variable(filterx_scope_lookup_variable(taker, handle, 0), 1);

  /* the variable moved to taker, nothing is left above */
  FilterXScope *last = filterx_scope_new(taker, l);
  cr_assert(eq(ptr, last->lookup_parent, taker));
  _assert_integer_variable(filterx_scope_lookup_variable(last, handle, 0), 1);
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

  FilterXScope *owner = _new_scope_with_declared_variable(l, handle, 1);
  FilterXScope *fork_point = filterx_scope_new(owner, l);
  filterx_scope_mark_fork_point(fork_point);

  /* copied, not moved: the other branches need it too */
  FilterXScope *branch = filterx_scope_new(fork_point, l);
  _assert_integer_variable(filterx_scope_lookup_variable(branch, handle, 0), 1);
  _assert_integer_variable(_get_first_slot(owner), 1);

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

  FilterXScope *owner = _new_scope_with_declared_variable(l, handle, 1);
  FilterXScope *borrower = filterx_scope_new(owner, rol);
  FilterXVariable *v = filterx_scope_lookup_variable(borrower, handle, 0);
  FilterXObject *o = filterx_integer_new(2);
  filterx_scope_set_variable(borrower, v, &o, FALSE);
  filterx_object_unref(o);

  FilterXScope *child = filterx_scope_new(borrower, l);
  _assert_integer_variable(filterx_scope_lookup_variable(child, handle, 0), 2);

  filterx_scope_free(child);
  filterx_scope_free(borrower);
  filterx_scope_free(owner);
  filterx_scope_variable_layout_free(rol);
  filterx_scope_variable_layout_free(l);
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

/* assigns @value (taken over) to the variable of @handle in @scope */
static void
_set_string(FilterXScope *scope, FilterXVariableType type, FilterXVariableHandle handle, const gchar *value)
{
  gint idx = filterx_scope_variable_layout_get_index(scope->layout, handle);
  cr_assert_geq(idx, 0);

  FilterXVariable *v = filterx_scope_lookup_variable_for_overwrite(scope, handle, idx);
  if (!v)
    v = filterx_scope_register_variable(scope, type, handle, idx);

  FilterXObject *o = filterx_string_new(value, -1);
  filterx_scope_set_variable(scope, v, &o, TRUE);
  filterx_object_unref(o);
}

static void
_assert_string_variable(FilterXScope *scope, FilterXVariableHandle handle, const gchar *expected)
{
  gint idx = filterx_scope_variable_layout_get_index(scope->layout, handle);
  cr_assert_geq(idx, 0);

  FilterXVariable *v = filterx_scope_lookup_variable(scope, handle, idx);
  cr_assert_not_null(v);
  cr_assert_not_null(v->value);

  gsize len;
  const gchar *str = filterx_string_get_value_ref(v->value, &len);
  cr_assert_eq(len, strlen(expected));
  cr_assert(memcmp(str, expected, len) == 0);
}

static void
_assert_message_value(LogMessage *msg, FilterXVariableHandle handle, const gchar *expected)
{
  NVHandle nv_handle = filterx_variable_handle_to_nv_handle(handle);

  if (!expected)
    {
      cr_assert_not(log_msg_is_value_set(msg, nv_handle), "%s is set in the message",
                    log_msg_get_value_name(nv_handle, NULL));
      return;
    }

  gssize len;
  LogMessageValueType type;
  const gchar *value = log_msg_get_value_if_set_with_type(msg, nv_handle, &len, &type);
  cr_assert_not_null(value, "%s is not set in the message", log_msg_get_value_name(nv_handle, NULL));
  cr_assert_eq(len, strlen(expected));
  cr_assert(memcmp(value, expected, len) == 0);
}

static FilterXScope *
_begin_frame(FilterXScope *parent, FilterXScopeVariableLayout *layout)
{
  gsize size = filterx_scope_get_frame_alloc_size(parent, layout);
  FilterXScope *frame = g_malloc(size);

  filterx_scope_begin_frame(frame, size, parent, layout);
  return frame;
}

static void
_discard_frame(FilterXScope *frame)
{
  filterx_scope_discard_frame(frame);
  g_free(frame);
}

/* a sync would commit the changes of the frame early: the duplicate keeps
 * them in a level of their own, the frame, with a message of its own */
Test(filterx_scope, test_scope_dup_of_a_frame_keeps_its_changes_apart)
{
  FilterXVariableHandle block_mt = filterx_map_varname_to_handle("$block", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle frame_mt = filterx_map_varname_to_handle("$frame", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle block_floating = filterx_map_varname_to_handle("blockvar", FX_VAR_FLOATING);
  FilterXVariableHandle frame_floating = filterx_map_varname_to_handle("framevar", FX_VAR_FLOATING);
  FilterXVariableHandle handles[] = { block_mt, frame_mt, block_floating, frame_floating };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXScope *block = filterx_scope_new(NULL, l);
  filterx_scope_set_message(block, msg);
  _set_string(block, FX_VAR_MESSAGE_TIED, block_mt, "b");
  _set_string(block, FX_VAR_FLOATING, block_floating, "bv");

  FilterXScope *frame = _begin_frame(block, NULL);
  _set_string(frame, FX_VAR_MESSAGE_TIED, frame_mt, "f");
  _set_string(frame, FX_VAR_FLOATING, frame_floating, "fv");

  FilterXScope *dup = filterx_scope_dup(frame, _snapshot_value_by_ref);

  /* the live scopes are left alone: nothing was written to the message */
  _assert_message_value(msg, block_mt, NULL);
  _assert_message_value(msg, frame_mt, NULL);
  FilterXVariable *v = filterx_scope_lookup_own_variable(block, filterx_scope_variable_layout_get_index(l, block_mt));
  cr_assert(v && filterx_variable_is_assigned(v));

  _discard_frame(frame);
  filterx_scope_free(block);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);

  cr_assert(filterx_scope_is_frame(dup));
  FilterXScope *dup_block = dup->parent_scope;
  cr_assert_not_null(dup_block);
  cr_assert_not(filterx_scope_is_frame(dup_block));
  cr_assert(filterx_scope_is_fork_point(dup_block));

  /* the same block: the same layout and generation */
  cr_assert(dup->layout == dup_block->layout);
  cr_assert_eq(dup->generation, dup_block->generation);

  /* the changes of the block in both messages, those of the frame only in its own */
  cr_assert(filterx_scope_has_message_of_its_own(dup));
  _assert_message_value(dup_block->msg, block_mt, "b");
  _assert_message_value(dup_block->msg, frame_mt, NULL);
  _assert_message_value(dup->msg, block_mt, "b");
  _assert_message_value(dup->msg, frame_mt, "f");

  /* the plain floating variable of the block survives, it is the same block */
  _assert_string_variable(dup_block, block_floating, "bv");
  _assert_string_variable(dup, frame_floating, "fv");
  _assert_string_variable(dup, block_floating, "bv");

  filterx_scope_free(dup);
}

/* a frame that changed the message directly has a message of its own: the
 * changes below it are written there too, a frame borrowing the message
 * of its parent gets the message of the level below */
Test(filterx_scope, test_scope_dup_of_nested_frames_gives_each_a_message)
{
  FilterXVariableHandle block_mt = filterx_map_varname_to_handle("$block", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle outer_mt = filterx_map_varname_to_handle("$outer", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle inner_mt = filterx_map_varname_to_handle("$inner", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle direct = filterx_map_varname_to_handle("$direct", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle handles[] = { block_mt, outer_mt, inner_mt };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXScope *block = filterx_scope_new(NULL, l);
  filterx_scope_set_message(block, msg);
  _set_string(block, FX_VAR_MESSAGE_TIED, block_mt, "b");

  FilterXScope *outer = _begin_frame(block, NULL);
  _set_string(outer, FX_VAR_MESSAGE_TIED, outer_mt, "o");

  /* what filterx_eval_make_message_writable() does in a frame */
  FilterXScope *inner = _begin_frame(outer, NULL);
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  LogMessage *inner_msg = log_msg_clone_cow(msg, &path_options);
  log_msg_set_value(inner_msg, filterx_variable_handle_to_nv_handle(direct), "d", -1);
  filterx_scope_set_message(inner, inner_msg);
  log_msg_unref(inner_msg);
  _set_string(inner, FX_VAR_MESSAGE_TIED, inner_mt, "i");

  FilterXScope *dup = filterx_scope_dup(inner, _snapshot_value_by_ref);

  _discard_frame(inner);
  _discard_frame(outer);
  filterx_scope_free(block);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);

  FilterXScope *dup_outer = dup->parent_scope;
  FilterXScope *dup_block = dup_outer->parent_scope;
  cr_assert(filterx_scope_is_frame(dup));
  cr_assert(filterx_scope_is_frame(dup_outer));
  cr_assert_not(filterx_scope_is_frame(dup_block));

  _assert_message_value(dup_block->msg, block_mt, "b");
  _assert_message_value(dup_block->msg, outer_mt, NULL);
  _assert_message_value(dup_block->msg, direct, NULL);

  _assert_message_value(dup_outer->msg, block_mt, "b");
  _assert_message_value(dup_outer->msg, outer_mt, "o");
  _assert_message_value(dup_outer->msg, inner_mt, NULL);
  _assert_message_value(dup_outer->msg, direct, NULL);

  _assert_message_value(dup->msg, block_mt, "b");
  _assert_message_value(dup->msg, outer_mt, "o");
  _assert_message_value(dup->msg, inner_mt, "i");
  _assert_message_value(dup->msg, direct, "d");

  filterx_scope_free(dup);
}

/* the block of the frame owns no variable, still the frame may only copy those of the ancestors */
Test(filterx_scope, test_discarding_the_dup_of_a_frame_leaves_the_variables_of_the_ancestors_alone)
{
  FilterXVariableHandle declared = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { declared };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXScope *owner = filterx_scope_new(NULL, l);
  filterx_scope_set_message(owner, msg);
  _set_string(owner, FX_VAR_DECLARED_FLOATING, declared, "value");
  FilterXScope *block = filterx_scope_new(owner, l);
  FilterXScope *frame = _begin_frame(block, NULL);

  FilterXScope *dup = filterx_scope_dup(frame, _snapshot_value_by_ref);

  _discard_frame(frame);
  filterx_scope_free(block);
  filterx_scope_free(owner);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);

  FilterXScope *dup_block = dup->parent_scope;
  _assert_string_variable(dup, declared, "value");
  filterx_scope_discard_frame(dup);
  filterx_scope_free_closed_frame(dup);
  _assert_string_variable(dup_block, declared, "value");

  filterx_scope_free(dup_block);
}

/* the frame of a named body has a layout of its own: so does its duplicate */
Test(filterx_scope, test_scope_dup_of_a_frame_of_another_block)
{
  FilterXVariableHandle block_floating = filterx_map_varname_to_handle("blockvar", FX_VAR_FLOATING);
  FilterXVariableHandle body_floating = filterx_map_varname_to_handle("bodyvar", FX_VAR_FLOATING);
  FilterXVariableHandle block_handles[] = { block_floating, body_floating };
  FilterXVariableHandle body_handles[] = { body_floating };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(block_handles,
                                  G_N_ELEMENTS(block_handles));
  FilterXScopeVariableLayout *body_l = filterx_scope_variable_layout_new_from_handles(body_handles,
                                       G_N_ELEMENTS(body_handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXScope *block = filterx_scope_new(NULL, l);
  filterx_scope_set_message(block, msg);
  _set_string(block, FX_VAR_FLOATING, block_floating, "bv");

  FilterXScope *frame = _begin_frame(block, body_l);
  _set_string(frame, FX_VAR_FLOATING, body_floating, "body");

  FilterXScope *dup = filterx_scope_dup(frame, _snapshot_value_by_ref);

  _discard_frame(frame);
  filterx_scope_free(block);
  filterx_scope_variable_layout_free(body_l);
  filterx_scope_variable_layout_free(l);
  log_msg_unref(msg);

  cr_assert(filterx_scope_is_frame(dup));
  cr_assert(dup->layout != dup->parent_scope->layout);
  cr_assert_eq(dup->layout->num_variables, 1);
  cr_assert_neq(dup->generation, dup->parent_scope->generation);
  _assert_string_variable(dup, body_floating, "body");
  _assert_string_variable(dup->parent_scope, block_floating, "bv");

  filterx_scope_free(dup);
}

/* after a reload the open frames of a snapshot are moved to the layout of
 * the new compilation of the block, where the new expressions find their
 * variables, and they can still be committed or discarded one by one */
/* block -> if atomic in it -> call -> if atomic in the body */
Test(filterx_scope, test_scope_resumed_from_a_snapshot_in_a_call_uses_the_layout_of_each_block)
{
  FilterXVariableHandle added = filterx_map_varname_to_handle("added", FX_VAR_FLOATING);
  FilterXVariableHandle local = filterx_map_varname_to_handle("local", FX_VAR_FLOATING);
  FilterXVariableHandle exported = filterx_map_varname_to_handle("exported", FX_VAR_FLOATING);
  FilterXVariableHandle not_exported = filterx_map_varname_to_handle("not_exported", FX_VAR_FLOATING);
  FilterXVariableHandle block_handles[] = { local, exported, not_exported };
  FilterXVariableHandle body_handles[] = { exported, local, not_exported };
  FilterXVariableHandle new_block_handles[] = { added, local, exported };
  FilterXVariableHandle new_body_handles[] = { added, exported, local, not_exported };
  FilterXScopeVariableLayout *block_l = filterx_scope_variable_layout_new_from_handles(block_handles, 3);
  FilterXScopeVariableLayout *body_l = filterx_scope_variable_layout_new_from_handles(body_handles, 3);
  FilterXScopeVariableLayout *new_block_l = filterx_scope_variable_layout_new_from_handles(new_block_handles, 3);
  FilterXScopeVariableLayout *new_body_l = filterx_scope_variable_layout_new_from_handles(new_body_handles, 4);

  LogMessage *msg = log_msg_new_empty();
  FilterXScope *block = filterx_scope_new(NULL, block_l);
  filterx_scope_set_message(block, msg);
  _set_string(block, FX_VAR_FLOATING, local, "of the block");
  FilterXScope *block_atomic = _begin_frame(block, NULL);
  FilterXScope *call = _begin_frame(block_atomic, body_l);
  _set_string(call, FX_VAR_FLOATING, local, "of the body");
  FilterXScope *body_atomic = _begin_frame(call, NULL);
  _set_string(body_atomic, FX_VAR_DECLARED_FLOATING, exported, "exported");
  _set_string(body_atomic, FX_VAR_DECLARED_FLOATING, not_exported, "not exported anymore");

  FilterXScope *dup = filterx_scope_dup(body_atomic, _snapshot_value_by_ref);

  _discard_frame(body_atomic);
  _discard_frame(call);
  _discard_frame(block_atomic);
  filterx_scope_free(block);
  filterx_scope_variable_layout_free(block_l);
  filterx_scope_variable_layout_free(body_l);
  log_msg_unref(msg);

  FilterXScopeResumeLevel levels[] = { { new_block_l, 1 }, { new_body_l, 1 } };
  cr_assert_null(filterx_scope_new_resumed(dup, levels, 1));
  levels[0].num_frames = 0;
  cr_assert_null(filterx_scope_new_resumed(dup, levels, 2));
  levels[0].num_frames = 1;
  FilterXScope *scope = filterx_scope_new_resumed(dup, levels, 2);
  cr_assert_not_null(scope);
  filterx_scope_variable_layout_free(new_block_l);
  filterx_scope_variable_layout_free(new_body_l);

  cr_assert_eq(scope->layout->num_variables, 4);
  cr_assert(scope->layout == scope->parent_scope->layout);
  _assert_string_variable(scope, local, "of the body");
  _assert_string_variable(scope, exported, "exported");

  for (gint i = 0; i < 3; i++)
    {
      FilterXScope *frame = scope;

      cr_assert(filterx_scope_is_frame(frame));
      scope = frame->parent_scope;
      filterx_scope_commit_frame(frame);
      filterx_scope_free_closed_frame(frame);
    }

  cr_assert_not(filterx_scope_is_frame(scope));
  cr_assert_eq(scope->layout->num_variables, 3);
  _assert_string_variable(scope, local, "of the block");
  _assert_string_variable(scope, exported, "exported");
  filterx_scope_free(scope);
}

Test(filterx_scope, test_scope_resumed_from_a_snapshot_with_frames_moves_them_to_the_new_layout)
{
  FilterXVariableHandle block_floating = filterx_map_varname_to_handle("blockvar", FX_VAR_FLOATING);
  FilterXVariableHandle outer_floating = filterx_map_varname_to_handle("outervar", FX_VAR_FLOATING);
  FilterXVariableHandle inner_floating = filterx_map_varname_to_handle("innervar", FX_VAR_FLOATING);
  FilterXVariableHandle gone = filterx_map_varname_to_handle("gonevar", FX_VAR_FLOATING);
  FilterXVariableHandle added = filterx_map_varname_to_handle("addedvar", FX_VAR_FLOATING);
  FilterXVariableHandle inner_mt = filterx_map_varname_to_handle("$inner", FX_VAR_MESSAGE_TIED);
  FilterXVariableHandle old_handles[] = { block_floating, outer_floating, inner_floating, gone, inner_mt };
  FilterXVariableHandle new_handles[] = { added, block_floating, outer_floating, inner_floating, inner_mt };
  FilterXScopeVariableLayout *old_l = filterx_scope_variable_layout_new_from_handles(old_handles,
                                      G_N_ELEMENTS(old_handles));
  FilterXScopeVariableLayout *new_l = filterx_scope_variable_layout_new_from_handles(new_handles,
                                      G_N_ELEMENTS(new_handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXScope *block = filterx_scope_new(NULL, old_l);
  filterx_scope_set_message(block, msg);
  _set_string(block, FX_VAR_FLOATING, block_floating, "bv");

  FilterXScope *outer = _begin_frame(block, NULL);
  _set_string(outer, FX_VAR_FLOATING, outer_floating, "ov");
  FilterXScope *inner = _begin_frame(outer, NULL);
  _set_string(inner, FX_VAR_FLOATING, inner_floating, "iv");
  _set_string(inner, FX_VAR_FLOATING, gone, "gv");
  _set_string(inner, FX_VAR_MESSAGE_TIED, inner_mt, "i");

  FilterXScope *dup = filterx_scope_dup(inner, _snapshot_value_by_ref);

  _discard_frame(inner);
  _discard_frame(outer);
  filterx_scope_free(block);
  filterx_scope_variable_layout_free(old_l);
  log_msg_unref(msg);

  LogMessage *inner_msg = dup->msg;
  LogMessage *outer_msg = dup->parent_scope->msg;
  FilterXScopeResumeLevel level = { .layout = new_l, .num_frames = 1 };
  cr_assert_null(filterx_scope_new_resumed(dup, &level, 1), "the frames do not match, the snapshot is left alone");
  level.num_frames = 2;
  FilterXScope *resumed_inner = filterx_scope_new_resumed(dup, &level, 1);
  filterx_scope_variable_layout_free(new_l);

  FilterXScope *resumed_outer = resumed_inner->parent_scope;
  FilterXScope *resumed_block = resumed_outer->parent_scope;
  cr_assert(filterx_scope_is_frame(resumed_inner));
  cr_assert(filterx_scope_is_frame(resumed_outer));
  cr_assert_not(filterx_scope_is_frame(resumed_block));
  cr_assert(filterx_scope_is_fork_point(resumed_block));
  cr_assert(filterx_scope_is_fork_point(resumed_outer));
  cr_assert_not(filterx_scope_is_fork_point(resumed_block->parent_scope));

  /* every level is under the new layout and keeps its message */
  cr_assert_eq(resumed_block->layout->num_variables, G_N_ELEMENTS(new_handles));
  cr_assert(resumed_outer->layout == resumed_block->layout);
  cr_assert(resumed_inner->layout == resumed_block->layout);
  cr_assert(resumed_inner->msg == inner_msg);
  cr_assert(resumed_outer->msg == outer_msg);
  _assert_message_value(resumed_inner->msg, inner_mt, "i");

  _assert_string_variable(resumed_inner, inner_floating, "iv");
  _assert_string_variable(resumed_inner, outer_floating, "ov");
  _assert_string_variable(resumed_inner, block_floating, "bv");
  /* no slot in the new layout */
  cr_assert_eq(filterx_scope_variable_layout_get_index(resumed_inner->layout, gone), -1);

  /* the inner frame is committed to the outer one, which is then discarded */
  filterx_scope_commit_frame(resumed_inner);
  filterx_scope_free_closed_frame(resumed_inner);
  cr_assert(resumed_outer->msg == inner_msg);
  _assert_string_variable(resumed_outer, inner_floating, "iv");

  filterx_scope_discard_frame(resumed_outer);
  filterx_scope_free_closed_frame(resumed_outer);
  cr_assert_not(filterx_scope_is_fork_point(resumed_block));
  _assert_string_variable(resumed_block, block_floating, "bv");
  gint idx = filterx_scope_variable_layout_get_index(resumed_block->layout, inner_floating);
  cr_assert_null(filterx_scope_lookup_variable(resumed_block, inner_floating, idx));
  idx = filterx_scope_variable_layout_get_index(resumed_block->layout, outer_floating);
  cr_assert_null(filterx_scope_lookup_variable(resumed_block, outer_floating, idx));

  filterx_scope_free(resumed_block);
}

/* the resumed block owns no variable, still the frame may only copy those of the snapshot */
Test(filterx_scope, test_discarding_a_resumed_frame_leaves_the_variables_of_the_snapshot_alone)
{
  FilterXVariableHandle declared = filterx_map_varname_to_handle("declaredvar", FX_VAR_DECLARED_FLOATING);
  FilterXVariableHandle handles[] = { declared };
  FilterXScopeVariableLayout *l = filterx_scope_variable_layout_new_from_handles(handles, G_N_ELEMENTS(handles));

  LogMessage *msg = log_msg_new_empty();
  FilterXScope *block = filterx_scope_new(NULL, l);
  filterx_scope_set_message(block, msg);
  _set_string(block, FX_VAR_DECLARED_FLOATING, declared, "value");
  FilterXScope *frame = _begin_frame(block, NULL);

  FilterXScope *dup = filterx_scope_dup(frame, _snapshot_value_by_ref);

  _discard_frame(frame);
  filterx_scope_free(block);
  log_msg_unref(msg);

  FilterXScopeResumeLevel level = { .layout = l, .num_frames = 1 };
  FilterXScope *resumed = filterx_scope_new_resumed(dup, &level, 1);
  filterx_scope_variable_layout_free(l);

  FilterXScope *resumed_block = resumed->parent_scope;
  _assert_string_variable(resumed, declared, "value");
  filterx_scope_discard_frame(resumed);
  filterx_scope_free_closed_frame(resumed);
  _assert_string_variable(resumed_block, declared, "value");

  filterx_scope_free(resumed_block);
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
