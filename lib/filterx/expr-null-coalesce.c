/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2024 shifter <shifter@axoflow.com>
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

#include "filterx/expr-null-coalesce.h"
#include "filterx/expr-literal.h"
#include "filterx/object-null.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-message-value.h"

typedef struct _FilterXNullCoalesce FilterXNullCoalesce;

struct _FilterXNullCoalesce
{
  FilterXBinaryOp super;
};

static inline gboolean
_is_missing(FilterXObject *lhs_object)
{
  if (!lhs_object)
    {
      filterx_eval_dump_errors("FilterX: null coalesce suppressing error");
      return TRUE;
    }

  return filterx_object_is_type(lhs_object, &FILTERX_TYPE_NAME(null))
         || (filterx_object_is_type(lhs_object, &FILTERX_TYPE_NAME(message_value))
             && filterx_message_value_get_type(lhs_object) == LM_VT_NULL);
}

static FilterXObject *
_eval_null_coalesce(FilterXExpr *s)
{
  FilterXNullCoalesce *self = (FilterXNullCoalesce *) s;

  FilterXObject *lhs_object = filterx_expr_eval(self->super.lhs);
  if (_is_missing(lhs_object))
    {
      FilterXObject *rhs_object = filterx_expr_eval(self->super.rhs);
      filterx_object_unref(lhs_object);
      return rhs_object;
    }
  return lhs_object;
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

__attribute__((used))
gboolean
fx_jit_null_coalesce_is_missing(FilterXObject *lhs_object)
{
  return _is_missing(lhs_object);
}

static FilterXIRValue
_null_coalesce_compile(FilterXExpr *s, FilterXJIT *jit)
{
  FilterXNullCoalesce *self = (FilterXNullCoalesce *) s;
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRValue block = filterx_jit_ir_get_current_block(jit);

  FilterXIRValue lhs = filterx_expr_compile_or_eval(self->super.lhs, jit);
  FilterXIRType param_tys[] = { ffi->ptr_ty };
  FilterXIRValue missing = fx_jit_emit_extern_call(jit, "fx_jit_null_coalesce_is_missing", ffi->i32_ty,
                                                   param_tys, &lhs, 1);
  FilterXIRValue is_missing = LLVMBuildICmp(ir, LLVMIntNE, missing, LLVMConstInt(ffi->i32_ty, 0, FALSE),
                                            "is_missing");
  FilterXIRSequence lhs_seq = LLVMGetInsertBlock(ir);
  FilterXIRSequence eval_rhs = filterx_jit_ir_add_new_sequence_to_block(jit, "null_coalesce_rhs", block);
  FilterXIRSequence finish = filterx_jit_ir_add_new_sequence_to_block(jit, "null_coalesce_finish", block);
  LLVMBuildCondBr(ir, is_missing, eval_rhs, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, eval_rhs);
  FilterXIRValue rhs = filterx_expr_compile_or_eval(self->super.rhs, jit);
  fx_jit_emit_object_unref(jit, lhs);
  FilterXIRSequence rhs_seq = LLVMGetInsertBlock(ir);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, finish);
  FilterXIRValue result = LLVMBuildPhi(ir, ffi->ptr_ty, "null_coalesce_result");
  FilterXIRValue incoming_values[] = { lhs, rhs };
  FilterXIRSequence incoming_blocks[] = { lhs_seq, rhs_seq };
  LLVMAddIncoming(result, incoming_values, incoming_blocks, 2);
  return result;
}

#endif

static FilterXExpr *
_optimize(FilterXExpr *s)
{
  FilterXNullCoalesce *self = (FilterXNullCoalesce *) s;

  if (!filterx_expr_is_literal(self->super.lhs))
    return NULL;

  FilterXObject *lhs_object = filterx_literal_get_value(self->super.lhs);
  if (!lhs_object || filterx_object_is_type(lhs_object, &FILTERX_TYPE_NAME(null)))
    {
      filterx_object_unref(lhs_object);
      return filterx_expr_ref(self->super.rhs);
    }

  filterx_object_unref(lhs_object);
  return filterx_expr_ref(self->super.lhs);
}

FilterXExpr *
filterx_null_coalesce_new(FilterXExpr *lhs, FilterXExpr *rhs)
{
  FilterXNullCoalesce *self = g_new0(FilterXNullCoalesce, 1);
  filterx_binary_op_init_instance(&self->super, "null_coalesce", FXE_READ, lhs, rhs);
  self->super.super.eval = _eval_null_coalesce;
  self->super.super.optimize = _optimize;
#if SYSLOG_NG_ENABLE_JIT
  self->super.super.compile = _null_coalesce_compile;
#endif
  return &self->super.super;
}
