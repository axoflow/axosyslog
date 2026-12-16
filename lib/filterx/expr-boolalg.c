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
#include "filterx/expr-boolalg.h"
#include "filterx/object-primitive.h"
#include "filterx/expr-literal.h"
#include "filterx/filterx-eval.h"

static inline gboolean
_literal_expr_truthy(FilterXExpr *expr)
{
  FilterXObject *result = filterx_literal_get_value(expr);
  g_assert(result);

  gboolean truthy = filterx_object_truthy(result);
  filterx_object_unref(result);

  return truthy;
}

static FilterXExpr *
_optimize_not(FilterXExpr *s)
{
  FilterXUnaryOp *self = (FilterXUnaryOp *) s;

  if (!filterx_expr_is_literal(self->operand))
    return NULL;

  return filterx_literal_new(filterx_boolean_new(!_literal_expr_truthy(self->operand)));
}

static FilterXObject *
_eval_not(FilterXExpr *s)
{
  FilterXUnaryOp *self = (FilterXUnaryOp *) s;

  FilterXObject *result = filterx_expr_eval(self->operand);
  if (!result)
    {
      return NULL;
    }

  gboolean truthy = filterx_object_truthy(result);
  filterx_object_unref(result);

  if (truthy)
    return filterx_boolean_new(FALSE);
  else
    return filterx_boolean_new(TRUE);
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

static FilterXIRValue
_emit_truthy_and_release(FilterXJIT *jit, FilterXIRValue value)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);

  FilterXIRValue truthy = fx_jit_emit_object_truthy(jit, value);
  fx_jit_emit_object_unref(jit, value);
  return LLVMBuildICmp(ir, LLVMIntNE, truthy, LLVMConstInt(ffi->i32_ty, 0, FALSE), "is_truthy");
}

static FilterXIRValue
_emit_boolean(FilterXJIT *jit, FilterXIRValue is_true)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);

  return fx_jit_emit_boolean_from_truthy(jit, LLVMBuildZExt(ir, is_true, ffi->i32_ty, ""));
}

static FilterXIRValue
_not_compile(FilterXExpr *s, FilterXJIT *jit)
{
  FilterXUnaryOp *self = (FilterXUnaryOp *) s;
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRValue block = filterx_jit_ir_get_current_block(jit);
  FilterXIRValue failed_result = LLVMConstNull(ffi->ptr_ty);

  FilterXIRSequence failed = filterx_jit_ir_add_new_sequence_to_block(jit, "not_failed", block);
  FilterXIRSequence finish = filterx_jit_ir_add_new_sequence_to_block(jit, "not_finish", block);

  FilterXIRValue operand = filterx_expr_compile_or_eval(self->operand, jit);
  fx_jit_emit_exit_if(jit, LLVMBuildIsNull(ir, operand, "operand_is_null"), failed);
  FilterXIRValue negated = _emit_boolean(jit, LLVMBuildNot(ir, _emit_truthy_and_release(jit, operand), "is_falsy"));
  FilterXIRSequence negated_seq = LLVMGetInsertBlock(ir);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, failed);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, finish);
  FilterXIRValue result = LLVMBuildPhi(ir, ffi->ptr_ty, "not_result");
  FilterXIRValue incoming_values[] = { failed_result, negated };
  FilterXIRSequence incoming_blocks[] = { failed, negated_seq };
  LLVMAddIncoming(result, incoming_values, incoming_blocks, 2);
  return result;
}

static FilterXIRValue
_short_circuit_compile(FilterXExpr *s, FilterXJIT *jit, gboolean deciding_value)
{
  FilterXBinaryOp *self = (FilterXBinaryOp *) s;
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRValue block = filterx_jit_ir_get_current_block(jit);
  FilterXIRValue failed_result = LLVMConstNull(ffi->ptr_ty);

  FilterXIRSequence failed = filterx_jit_ir_add_new_sequence_to_block(jit, "boolalg_failed", block);
  FilterXIRSequence decided = filterx_jit_ir_add_new_sequence_to_block(jit, "boolalg_decided", block);
  FilterXIRSequence eval_rhs = filterx_jit_ir_add_new_sequence_to_block(jit, "boolalg_rhs", block);
  FilterXIRSequence finish = filterx_jit_ir_add_new_sequence_to_block(jit, "boolalg_finish", block);

  if (self->lhs)
    {
      FilterXIRValue lhs = filterx_expr_compile_or_eval(self->lhs, jit);
      fx_jit_emit_exit_if(jit, LLVMBuildIsNull(ir, lhs, "lhs_is_null"), failed);
      FilterXIRValue lhs_is_truthy = _emit_truthy_and_release(jit, lhs);
      if (deciding_value)
        LLVMBuildCondBr(ir, lhs_is_truthy, decided, eval_rhs);
      else
        LLVMBuildCondBr(ir, lhs_is_truthy, eval_rhs, decided);
    }
  else
    LLVMBuildBr(ir, eval_rhs);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, eval_rhs);
  FilterXIRValue rhs = filterx_expr_compile_or_eval(self->rhs, jit);
  fx_jit_emit_exit_if(jit, LLVMBuildIsNull(ir, rhs, "rhs_is_null"), failed);
  FilterXIRValue rhs_result = _emit_boolean(jit, _emit_truthy_and_release(jit, rhs));
  FilterXIRSequence rhs_seq = LLVMGetInsertBlock(ir);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, decided);
  FilterXIRValue decided_result = fx_jit_emit_boolean_new(jit, deciding_value);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, failed);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, finish);
  FilterXIRValue result = LLVMBuildPhi(ir, ffi->ptr_ty, "boolalg_result");
  FilterXIRValue incoming_values[] = { failed_result, decided_result, rhs_result };
  FilterXIRSequence incoming_blocks[] = { failed, decided, rhs_seq };
  LLVMAddIncoming(result, incoming_values, incoming_blocks, 3);
  return result;
}

static FilterXIRValue
_and_compile(FilterXExpr *s, FilterXJIT *jit)
{
  return _short_circuit_compile(s, jit, FALSE);
}

static FilterXIRValue
_or_compile(FilterXExpr *s, FilterXJIT *jit)
{
  return _short_circuit_compile(s, jit, TRUE);
}

#endif

FilterXExpr *
filterx_unary_not_new(FilterXExpr *operand)
{
  FilterXUnaryOp *self = g_new0(FilterXUnaryOp, 1);

  filterx_unary_op_init_instance(self, "not", FXE_READ, operand);
  self->super.optimize = _optimize_not;
  self->super.eval = _eval_not;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = filterx_expr_infer_types_boolean_result;
  self->super.compile = _not_compile;
#endif
  return &self->super;
}

static FilterXExpr *
_optimize_and(FilterXExpr *s)
{
  FilterXBinaryOp *self = (FilterXBinaryOp *) s;

  if (!filterx_expr_is_literal(self->lhs))
    return NULL;

  if (!_literal_expr_truthy(self->lhs))
    return filterx_literal_new(filterx_boolean_new(FALSE));

  if (!filterx_expr_is_literal(self->rhs))
    {
      /* we can't optimize the AND away, but the LHS is a literal & truthy
       * value.  In this case we won't need to evaluate this every time in
       * eval(), so unset it */
      filterx_expr_unref(self->lhs);
      self->lhs = NULL;
      return NULL;
    }

  return filterx_literal_new(filterx_boolean_new(_literal_expr_truthy(self->rhs)));
}

static FilterXObject *
_eval_and(FilterXExpr *s)
{
  FilterXBinaryOp *self = (FilterXBinaryOp *) s;

  /* we only evaluate our rhs if lhs is true, e.g.  we do fast circuit
   * evaluation just like most languages */

  if (self->lhs)
    {
      FilterXObject *result = filterx_expr_eval(self->lhs);
      if (!result)
        {
          return NULL;
        }

      gboolean lhs_truthy = filterx_object_truthy(result);
      filterx_object_unref(result);

      if (!lhs_truthy)
        return filterx_boolean_new(FALSE);
    }

  FilterXObject *result = filterx_expr_eval(self->rhs);
  if (!result)
    {
      return NULL;
    }

  gboolean rhs_truthy = filterx_object_truthy(result);
  filterx_object_unref(result);

  if (!rhs_truthy)
    return filterx_boolean_new(FALSE);

  return filterx_boolean_new(TRUE);
}

FilterXExpr *
filterx_binary_and_new(FilterXExpr *lhs, FilterXExpr *rhs)
{
  FilterXBinaryOp *self = g_new0(FilterXBinaryOp, 1);

  filterx_binary_op_init_instance(self, "and", FXE_READ, lhs, rhs);

  self->super.optimize = _optimize_and;
  self->super.eval = _eval_and;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = filterx_expr_infer_types_boolean_result;
  self->super.compile = _and_compile;
#endif
  return &self->super;

}

static FilterXExpr *
_optimize_or(FilterXExpr *s)
{
  FilterXBinaryOp *self = (FilterXBinaryOp *) s;

  if (!filterx_expr_is_literal(self->lhs))
    return NULL;

  if (_literal_expr_truthy(self->lhs))
    return filterx_literal_new(filterx_boolean_new(TRUE));

  if (!filterx_expr_is_literal(self->rhs))
    {
      /* we can't optimize the OR away (as rhs is not literal), but we do
       * know that the lhs is literal and is a falsy value.  In this case we
       * won't need to evaluate this every time in eval(), so unset it */

      filterx_expr_unref(self->lhs);
      self->lhs = NULL;
      return NULL;
    }

  return filterx_literal_new(filterx_boolean_new(_literal_expr_truthy(self->rhs)));
}

static FilterXObject *
_eval_or(FilterXExpr *s)
{
  FilterXBinaryOp *self = (FilterXBinaryOp *) s;

  /* we only evaluate our rhs if lhs is false, e.g.  we do fast circuit
   * evaluation just like most languages */

  if (self->lhs)
    {
      FilterXObject *result = filterx_expr_eval(self->lhs);
      if (!result)
        {
          return NULL;
        }

      gboolean lhs_truthy = filterx_object_truthy(result);
      filterx_object_unref(result);

      if (lhs_truthy)
        return filterx_boolean_new(TRUE);
    }

  FilterXObject *result = filterx_expr_eval(self->rhs);
  if (!result)
    {
      return NULL;
    }

  gboolean rhs_truthy = filterx_object_truthy(result);
  filterx_object_unref(result);

  if (rhs_truthy)
    return filterx_boolean_new(TRUE);

  return filterx_boolean_new(FALSE);
}

FilterXExpr *
filterx_binary_or_new(FilterXExpr *lhs, FilterXExpr *rhs)
{
  FilterXBinaryOp *self = g_new0(FilterXBinaryOp, 1);

  filterx_binary_op_init_instance(self, "or", FXE_READ, lhs, rhs);

  self->super.optimize = _optimize_or;
  self->super.eval = _eval_or;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = filterx_expr_infer_types_boolean_result;
  self->super.compile = _or_compile;
#endif
  return &self->super;
}
