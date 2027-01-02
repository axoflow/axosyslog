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
#include "filterx/expr-setattr.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-null.h"
#include "filterx/object-message-value.h"
#include "filterx/object-extractor.h"
#include "scratch-buffers.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"

typedef struct _FilterXSetAttr
{
  FilterXExpr super;
  FilterXExpr *object;
  FilterXObject *attr;
  FilterXExpr *new_value;
} FilterXSetAttr;

/* cloned must be cow_fork2-ed by the caller *before* lhs is evaluated, so
 * that the lhs traversal sees the rhs as shared and clones along the path
 * accordingly (e.g. for `d.x.y = d`). Both lhs and cloned are owned by us. */
static FilterXObject *
_do_setattr(FilterXSetAttr *self, FilterXObject *lhs, FilterXObject *cloned)
{
  if (!cloned)
    {
      goto error;
    }

  if (!lhs)
    {
      goto error;
    }

  if (!filterx_object_setattr(lhs, self->attr, &cloned))
    {
      filterx_eval_push_error_static_info("Failed to set-attribute to object",
                                          "setattr() method failed");
      goto error;
    }

  filterx_object_unref(lhs);
  return cloned;

error:
  filterx_object_unref(lhs);
  filterx_object_unref(cloned);
  return NULL;
}

static inline FilterXObject *
_suppress_error(void)
{
  filterx_eval_dump_and_clear_errors("FilterX: null coalesce assignment suppressing error");

  return filterx_null_new();
}

static FilterXObject *
_do_nullv_setattr(FilterXSetAttr *self, FilterXObject *lhs, FilterXObject *cloned)
{
  if (!cloned)
    {
      filterx_object_unref(lhs);
      return _suppress_error();
    }

  if (filterx_object_extract_null(cloned))
    {
      filterx_object_unref(lhs);
      return cloned;
    }

  return _do_setattr(self, lhs, cloned);
}

static FilterXObject *
_setattr_eval(FilterXExpr *s)
{
  FilterXSetAttr *self = (FilterXSetAttr *) s;

  /* NOTE: we need to fork the rhs first, so that the lhs will notice it is
   * shared and can clone accordingly.  This is needed to make sure
   * something like `d.sub = d` works.
   */

  FilterXObject *rhs = filterx_expr_eval(self->new_value);
  FilterXObject *cloned = rhs ? filterx_object_cow_fork2(rhs, NULL) : NULL;
  FilterXObject *lhs = cloned ? filterx_expr_eval_typed(self->object) : NULL;
  return _do_setattr(self, lhs, cloned);
}

static FilterXObject *
_nullv_setattr_eval(FilterXExpr *s)
{
  FilterXSetAttr *self = (FilterXSetAttr *) s;

  /* NOTE: we need to fork the rhs first, so that the lhs will notice it is
   * shared and can clone accordingly.  This is needed to make sure
   * something like `d.sub = d` works.
   */

  FilterXObject *rhs = filterx_expr_eval(self->new_value);
  FilterXObject *cloned = rhs ? filterx_object_cow_fork2(rhs, NULL) : NULL;
  FilterXObject *lhs = cloned ? filterx_expr_eval_typed(self->object) : NULL;
  return _do_nullv_setattr(self, lhs, cloned);
}

static void
_free(FilterXExpr *s)
{
  FilterXSetAttr *self = (FilterXSetAttr *) s;

  filterx_object_unref(self->attr);
  filterx_expr_unref(self->object);
  filterx_expr_unref(self->new_value);
  filterx_expr_free_method(s);
}

static gboolean
_setattr_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXSetAttr *self = (FilterXSetAttr *) s;

  FilterXExpr **exprs[] = { &self->object, &self->new_value };

  for (gsize i = 0; i < G_N_ELEMENTS(exprs); i++)
    {
      if (!filterx_expr_visit(s, exprs[i], f, user_data))
        return FALSE;
    }

  return TRUE;
}

/* the location this statement writes: one hop down its object, at the attribute it sets */
static gboolean
_setattr_get_path(FilterXExpr *s, FilterXAccessPath *path_out)
{
  FilterXSetAttr *self = (FilterXSetAttr *) s;

  if (!filterx_expr_get_path(self->object, path_out))
    return FALSE;

  filterx_access_path_append_step(path_out, filterx_access_path_intern_key(self->super.name));
  return TRUE;
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

__attribute__((used))
FilterXObject *
fx_jit_do_setattr(FilterXExpr *s, FilterXObject *lhs, FilterXObject *cloned)
{
  return _do_setattr((FilterXSetAttr *) s, lhs, cloned);
}

__attribute__((used))
FilterXObject *
fx_jit_do_nullv_setattr(FilterXExpr *s, FilterXObject *lhs, FilterXObject *cloned)
{
  return _do_nullv_setattr((FilterXSetAttr *) s, lhs, cloned);
}

static void
_setattr_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXSetAttr *self = (FilterXSetAttr *) s;

  filterx_expr_infer_types_default(s, env);
  filterx_type_env_update_on_write(env, s, self->new_value);
}

static void
_nullv_setattr_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXSetAttr *self = (FilterXSetAttr *) s;

  filterx_expr_infer_types_default(s, env);
  filterx_type_env_update_on_optional_write(env, s, self->new_value);
}

static inline FilterXIRValue
_emit_setattr_call(FilterXSetAttr *self, FilterXJIT *jit, const gchar *fn_name)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRValue block = filterx_jit_ir_get_current_block(jit);

  /* NOTE: we need to fork the rhs first, so that the lhs will notice it is
   * shared and can clone accordingly.  This is needed to make sure
   * something like `d.sub = d` works.
   */

  FilterXIRValue rhs = filterx_expr_compile_or_eval(self->new_value, jit);
  FilterXIRValue cloned = fx_jit_emit_object_cow_fork2(jit, rhs);

  /* the object is not evaluated if the rhs failed, just like in _setattr_eval() */
  FilterXIRSequence eval_object = filterx_jit_ir_create_sequence(jit, "setattr_eval_object", block);
  FilterXIRSequence store = filterx_jit_ir_create_sequence(jit, "setattr_store", block);
  FilterXIRSequence rhs_seq = LLVMGetInsertBlock(ir);
  LLVMBuildCondBr(ir, LLVMBuildIsNull(ir, cloned, "rhs_is_null"), store, eval_object);

  filterx_jit_ir_add_sequence_to_block(jit, eval_object, block);
  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, eval_object);
  FilterXIRValue object = filterx_expr_compile_or_eval_typed(self->object, jit);
  FilterXIRSequence object_seq = LLVMGetInsertBlock(ir);
  LLVMBuildBr(ir, store);

  filterx_jit_ir_add_sequence_to_block(jit, store, block);
  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, store);
  FilterXIRValue lhs = LLVMBuildPhi(ir, ffi->ptr_ty, "setattr_object");
  FilterXIRValue incoming_values[] = { LLVMConstNull(ffi->ptr_ty), object };
  FilterXIRSequence incoming_blocks[] = { rhs_seq, object_seq };
  LLVMAddIncoming(lhs, incoming_values, incoming_blocks, 2);

  FilterXIRValue args[] = { fx_jit_emit_const_ptr(jit, self), lhs, cloned };
  FilterXIRType param_tys[] = { ffi->ptr_ty, ffi->ptr_ty, ffi->ptr_ty };
  return fx_jit_emit_extern_call(jit, fn_name, ffi->ptr_ty, param_tys, args, 3);
}

static FilterXIRValue
_setattr_compile(FilterXExpr *s, FilterXJIT *jit)
{
  return _emit_setattr_call((FilterXSetAttr *) s, jit, "fx_jit_do_setattr");
}

static FilterXIRValue
_nullv_setattr_compile(FilterXExpr *s, FilterXJIT *jit)
{
  return _emit_setattr_call((FilterXSetAttr *) s, jit, "fx_jit_do_nullv_setattr");
}

#endif

/* Takes reference of object and new_value */
FilterXExpr *
filterx_setattr_new(FilterXExpr *object, FilterXObject *attr_name, FilterXExpr *new_value)
{
  FilterXSetAttr *self = filterx_expr_alloc(FilterXSetAttr);

  filterx_expr_init_instance(&self->super, "setattr", FXE_WRITE);
  self->super.eval = _setattr_eval;
  self->super.walk_children = _setattr_walk;
  self->super.free_fn = _free;
  self->super.get_path = _setattr_get_path;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _setattr_infer_types;
  self->super.compile = _setattr_compile;
#endif
  self->object = object;

  g_assert(filterx_object_is_type(attr_name, &FILTERX_TYPE_NAME(string)));
  self->attr = attr_name;

  self->new_value = new_value;
  self->super.ignore_falsy_result = TRUE;

  /* NOTE: name borrows the string value from the string object */
  self->super.name = filterx_string_get_value_ref_and_assert_nul(self->attr, NULL);
  return &self->super;
}

FilterXExpr *
filterx_nullv_setattr_new(FilterXExpr *object, FilterXObject *attr_name, FilterXExpr *new_value)
{
  FilterXExpr *self = filterx_setattr_new(object, attr_name, new_value);

  self->type = "nullv_setattr";
  self->eval = _nullv_setattr_eval;
#if SYSLOG_NG_ENABLE_JIT
  self->infer_types = _nullv_setattr_infer_types;
  self->compile = _nullv_setattr_compile;
#endif

  return self;
}
