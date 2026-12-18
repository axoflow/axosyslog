/*
 * Copyright (c) 2024 Balazs Scheidler <balazs.scheidler@axoflow.com>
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
#include "expr-plus-assign.h"
#include "filterx-eval.h"

typedef struct FilterXOperatorPlusAssign
{
  FilterXBinaryOp super;
} FilterXOperatorPlusAssign;

static FilterXObject *
_do_plus_assign(FilterXOperatorPlusAssign *self, FilterXObject *rhs_object)
{
  if (!rhs_object)
    {
      return NULL;
    }

  FilterXObject *res = filterx_expr_plus_assign(self->super.lhs, rhs_object);
  filterx_object_unref(rhs_object);
  return res;
}

static FilterXObject *
_eval_plus_assign(FilterXExpr *s)
{
  FilterXOperatorPlusAssign *self = (FilterXOperatorPlusAssign *) s;

  return _do_plus_assign(self, filterx_expr_eval_typed(self->super.rhs));
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

__attribute__((used))
FilterXObject *
fx_jit_plus_assign(FilterXOperatorPlusAssign *self, FilterXObject *rhs_object)
{
  return _do_plus_assign(self, rhs_object);
}

static FilterXIRValue
_plus_assign_compile(FilterXExpr *s, FilterXJIT *jit)
{
  FilterXOperatorPlusAssign *self = (FilterXOperatorPlusAssign *) s;
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);

  FilterXIRValue args[] = { fx_jit_emit_const_ptr(jit, self), filterx_expr_compile_or_eval_typed(self->super.rhs, jit) };
  FilterXIRType param_tys[] = { ffi->ptr_ty, ffi->ptr_ty };
  FilterXIRValue result = fx_jit_emit_extern_call(jit, "fx_jit_plus_assign", ffi->ptr_ty, param_tys, args, 2);

  filterx_jit_ir_clear_variables(jit);
  return result;
}

static void
_plus_assign_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXOperatorPlusAssign *self = (FilterXOperatorPlusAssign *) s;

  filterx_expr_infer_types(self->super.rhs, env);
  filterx_expr_infer_types(self->super.lhs, env);

  s->static_type = filterx_type_env_update_on_plus_assign(env, self->super.lhs, self->super.rhs);
}

#endif

FilterXExpr *
filterx_operator_plus_assign_new(FilterXExpr *lhs, FilterXExpr *rhs)
{
  FilterXOperatorPlusAssign *self = g_new0(FilterXOperatorPlusAssign, 1);
  filterx_binary_op_init_instance(&self->super, "plus-assign", FXE_WRITE, lhs, rhs);
  self->super.super.eval = _eval_plus_assign;
#if SYSLOG_NG_ENABLE_JIT
  self->super.super.infer_types = _plus_assign_infer_types;
  self->super.super.compile = _plus_assign_compile;
#endif
  self->super.super.ignore_falsy_result = TRUE;

  return &self->super.super;
}
