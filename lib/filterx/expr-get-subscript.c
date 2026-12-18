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
#include "filterx/expr-get-subscript.h"
#include "filterx/expr-literal.h"
#include "filterx/filterx-eval.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"

typedef struct _FilterXGetSubscript
{
  FilterXExpr super;
  FilterXExpr *operand;
  FilterXExpr *key;
} FilterXGetSubscript;

static FilterXObject *
_do_get_subscript(FilterXObject *variable, FilterXObject *key)
{
  FilterXObject *result = NULL;

  if (!key)
    {
      goto exit;
    }

  result = filterx_object_get_subscript(variable, key);
  if (!result)
    filterx_eval_push_error("Failed to get-subscript from object", key);

exit:
  filterx_object_unref(key);
  filterx_object_unref(variable);
  return result;
}

static FilterXObject *
_eval_get_subscript(FilterXExpr *s)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;

  FilterXObject *variable = filterx_expr_eval_typed(self->operand);
  if (!variable)
    {
      return NULL;
    }

  return _do_get_subscript(variable, filterx_expr_eval_typed(self->key));
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

__attribute__((used))
FilterXObject *
fx_jit_do_get_subscript(FilterXObject *variable, FilterXObject *key)
{
  return _do_get_subscript(variable, key);
}

static FilterXIRValue
_get_subscript_compile(FilterXExpr *s, FilterXJIT *jit)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRValue block = filterx_jit_ir_get_current_block(jit);
  FilterXIRValue failed_result = LLVMConstNull(ffi->ptr_ty);

  FilterXIRSequence failed = filterx_jit_ir_add_new_sequence_to_block(jit, "get_subscript_failed", block);
  FilterXIRSequence finish = filterx_jit_ir_add_new_sequence_to_block(jit, "get_subscript_finish", block);

  FilterXIRValue variable = filterx_expr_compile_or_eval_typed(self->operand, jit);
  fx_jit_emit_exit_if(jit, LLVMBuildIsNull(ir, variable, "variable_is_null"), failed);

  FilterXIRValue args[] = { variable, filterx_expr_compile_or_eval_typed(self->key, jit) };
  FilterXIRType param_tys[] = { ffi->ptr_ty, ffi->ptr_ty };
  FilterXIRValue element = fx_jit_emit_extern_call(jit, "fx_jit_do_get_subscript", ffi->ptr_ty, param_tys, args, 2);
  FilterXIRSequence element_seq = LLVMGetInsertBlock(ir);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, failed);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, finish);
  FilterXIRValue result = LLVMBuildPhi(ir, ffi->ptr_ty, "get_subscript_result");
  FilterXIRValue incoming_values[] = { failed_result, element };
  FilterXIRSequence incoming_blocks[] = { failed, element_seq };
  LLVMAddIncoming(result, incoming_values, incoming_blocks, 2);
  return result;
}

#endif

static gboolean
_assign(FilterXExpr *s, FilterXObject **new_value)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;
  gboolean success = FALSE;
  FilterXObject *key = NULL;

  FilterXObject *variable = filterx_expr_eval_typed(self->operand);
  if (!variable)
    goto error;

  key = filterx_expr_eval_typed(self->key);
  if (!key)
    goto error;

  if (!filterx_object_set_subscript(variable, key, new_value))
    {
      filterx_eval_push_error_static_info("Failed to assign to object",
                                          "set_subscript() method failed");
      goto error;
    }
  success = TRUE;
error:
  filterx_object_unref(variable);
  filterx_object_unref(key);
  return success;
}

static gboolean
_isset(FilterXExpr *s)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;
  FilterXObject *variable = filterx_expr_eval_typed(self->operand);
  if (!variable)
    {
      return FALSE;
    }

  FilterXObject *key = filterx_expr_eval_typed(self->key);
  if (!key)
    {
      filterx_object_unref(variable);
      return FALSE;
    }

  gboolean result = filterx_object_is_key_set(variable, key);

  filterx_object_unref(key);
  filterx_object_unref(variable);
  return result;
}

static gboolean
_unset(FilterXExpr *s)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;

  gboolean result = FALSE;

  FilterXObject *variable = filterx_expr_eval_typed(self->operand);
  if (!variable)
    {
      return FALSE;
    }

  FilterXObject *key = filterx_expr_eval_typed(self->key);
  if (!key)
    {
      goto exit;
    }

  result = filterx_object_unset_key(variable, key);
  if (!result)
    {
      filterx_eval_push_error_static_info("Failed to unset() from object", "Object does not support unset()");
      goto exit;
    }

exit:
  filterx_object_unref(key);
  filterx_object_unref(variable);
  return result;
}

static FilterXObject *
_move(FilterXExpr *s)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;

  FilterXObject *result = NULL;

  FilterXObject *variable = filterx_expr_eval_typed(self->operand);
  if (!variable)
    {
      return FALSE;
    }

  FilterXObject *key = filterx_expr_eval_typed(self->key);
  if (!key)
    {
      goto exit;
    }

  result = filterx_object_move_key(variable, key);
  if (!result)
    {
      filterx_eval_push_error_static_info("Failed to move() from object", "Object does not support move()");
      goto exit;
    }

exit:
  filterx_object_unref(key);
  filterx_object_unref(variable);
  return result;
}

static void
_free(FilterXExpr *s)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;
  filterx_expr_unref(self->key);
  filterx_expr_unref(self->operand);
  filterx_expr_free_method(s);
}

/* one hop down the operand's location, at the step its key names */
static gboolean
_get_subscript_get_path(FilterXExpr *s, FilterXAccessPath *path_out)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;

  if (!filterx_expr_get_path(self->operand, path_out))
    return FALSE;

  filterx_access_path_append_step(path_out, filterx_literal_key_expr_to_path_step(self->key));
  return TRUE;
}

static gboolean
_get_subscript_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXGetSubscript *self = (FilterXGetSubscript *) s;

  FilterXExpr **exprs[] = { &self->operand, &self->key };

  for (gsize i = 0; i < G_N_ELEMENTS(exprs); i++)
    {
      if (!filterx_expr_visit(s, exprs[i], f, user_data))
        return FALSE;
    }

  return TRUE;
}

/* NOTE: takes the object reference */
FilterXExpr *
filterx_get_subscript_new(FilterXExpr *operand, FilterXExpr *key)
{
  FilterXGetSubscript *self = g_new0(FilterXGetSubscript, 1);

  filterx_expr_init_instance(&self->super, FILTERX_EXPR_TYPE_NAME(get_subscript), FXE_READ);
  self->super.eval = _eval_get_subscript;
  self->super.is_set = _isset;
  self->super.assign = _assign;
  self->super.unset = _unset;
  self->super.walk_children = _get_subscript_walk;
  self->super.move = _move;
  self->super.free_fn = _free;
  self->super.get_path = _get_subscript_get_path;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = filterx_expr_infer_types_from_path;
  self->super.compile = _get_subscript_compile;
#endif
  self->operand = operand;
  self->key = key;
  return &self->super;
}

FILTERX_EXPR_DEFINE_TYPE(get_subscript);
