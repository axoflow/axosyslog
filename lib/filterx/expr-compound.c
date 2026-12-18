/*
 * Copyright (c) 2024 Axoflow
 * Copyright (c) 2024 Attila Szakacs <attila.szakacs@axoflow.com>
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

#include "filterx/expr-compound.h"
#include "filterx/filterx-plist.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-primitive.h"
#include "scratch-buffers.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"

#include <stdarg.h>

typedef struct _FilterXCompoundExpr
{
  FilterXExpr super;
  FilterXExprList exprs;
  /* whether this is a statement expression */
  gboolean return_value_of_last_expr;
} FilterXCompoundExpr;

static void
_trace_expr_result(FilterXExpr *expr, FilterXObject *result, gboolean success)
{
  ScratchBuffersMarker mark;
  GString *buf = scratch_buffers_alloc_and_mark(&mark);

  if (!filterx_object_repr(result, buf))
    {
      LogMessageValueType t;
      if (!filterx_object_marshal(result, buf, &t))
        g_assert_not_reached();
    }

  if (!success)
    msg_debug("FILTERX FALSY",
              filterx_expr_format_location_tag(expr),
              evt_tag_mem("value", buf->str, buf->len),
              evt_tag_str("type", filterx_object_get_type_name(result)));
  else
    msg_trace("FILTERX ESTEP",
              filterx_expr_format_location_tag(expr),
              evt_tag_mem("value", buf->str, buf->len),
              evt_tag_int("truthy", filterx_object_truthy(result)),
              evt_tag_str("type", filterx_object_get_type_name(result)));
  scratch_buffers_reclaim_marked(mark);
}

static __attribute__((noinline, cold)) gboolean
_report_expr_result(FilterXExpr *expr, FilterXObject *result, gboolean success)
{
  if (((!success && debug_flag) || trace_flag) && !expr->suppress_from_trace)
    _trace_expr_result(expr, result, success);

  if (!success)
    {
      filterx_eval_push_falsy_error("bailing out due to a falsy expr", result);
      filterx_eval_update_error_location_from_expr(expr);
    }

  return success;
}

static inline gboolean
_process_expr_result(FilterXExpr *expr, FilterXObject *result)
{
  gboolean success = expr->ignore_falsy_result || filterx_object_truthy(result);

  if (G_UNLIKELY(!success || trace_flag))
    return _report_expr_result(expr, result, success);

  return TRUE;
}

static gboolean
_eval_expr(FilterXExpr *expr, FilterXObject **result)
{
  *result = filterx_expr_eval(expr);

  if (!(*result))
    return FALSE;

  return _process_expr_result(expr, *result);
}

static inline gboolean
_is_control_modifier_set(FilterXEvalContext *context)
{
  if (G_UNLIKELY(context->eval_control_modifier != FXC_UNSET))
    {
      /* code flow modifier detected, short circuiting */
      return TRUE;
    }

  return FALSE;
}

/* return value indicates if the list of expessions ran through.  *result
 * contains the value of the last expression (even if we bailed out) */
static gboolean
_eval_exprs(FilterXCompoundExpr *self, FilterXObject **result, gsize start_index)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  *result = NULL;
  gsize exprs_len = filterx_expr_list_get_length(&self->exprs);
  for (gsize i = start_index; i < exprs_len; i++)
    {
      filterx_object_unref(*result);

      FilterXExpr *expr = filterx_expr_list_index_fast(&self->exprs, i);
      if (!_eval_expr(expr, result))
        return FALSE;

      if (_is_control_modifier_set(context))
        {
          filterx_object_unref(*result);
          *result = NULL;
          break;
        }
    }

  /* we exit the loop with a ref to *result, which we return */
  return TRUE;
}

static inline FilterXObject *
_process_compound_result(FilterXCompoundExpr *self, gboolean success, FilterXObject *result)
{
  if (!success)
    {
      filterx_object_unref(result);
      return NULL;
    }

  if (!result || !self->return_value_of_last_expr)
    {
      filterx_object_unref(result);

      /* an empty list of statements, or a compound statement where the
        * result is ignored.  implicitly TRUE */
      result = filterx_boolean_new(TRUE);
    }

  return result;
}

static FilterXObject *
_eval_compound_start(FilterXCompoundExpr *self, gsize start_index)
{
  FilterXObject *result = NULL;

  gboolean success = _eval_exprs(self, &result, start_index);
  result = _process_compound_result(self, success, result);
  return result;
}

static FilterXObject *
_eval_compound(FilterXExpr *s)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;

  return _eval_compound_start(self, 0);
}

FilterXObject *
filterx_compound_expr_eval_ext(FilterXExpr *s, gsize start_index)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;

  return _eval_compound_start(self, start_index);
}

static gboolean
_init(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;

  filterx_expr_list_seal(&self->exprs);
  return filterx_expr_init_method(s, cfg);
}

static void
_free(FilterXExpr *s)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;

  filterx_expr_list_clear(&self->exprs);
  filterx_expr_free_method(s);
}

/* Takes reference of expr */

gsize
filterx_compound_expr_get_count(FilterXExpr *s)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;
  return filterx_expr_list_get_length(&self->exprs);
}

void
filterx_compound_expr_add_ref(FilterXExpr *s, FilterXExpr *expr)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;

  filterx_expr_list_add_ref(&self->exprs, expr);
  expr->statement = TRUE;
}

/* Takes reference of expr_list */
void
filterx_compound_expr_add_list_ref(FilterXExpr *s, GList *expr_list)
{
  for (GList *elem = expr_list; elem; elem = elem->next)
    {
      filterx_compound_expr_add_ref(s, elem->data);
    }
  g_list_free(expr_list);
}

static gboolean
_expr_walk_cb(FilterXExpr **value, gpointer user_data)
{
  gpointer *args = user_data;
  FilterXExpr *expr = args[0];
  FilterXExprWalkFunc f = args[1];
  gpointer udata = args[2];

  return filterx_expr_visit(expr, value, *f, udata);
}

gboolean
_compound_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;

  gpointer args[] =  { s, f, user_data };
  return filterx_expr_list_foreach_ref(&self->exprs, _expr_walk_cb, args);
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

__attribute__((used))
void
fx_jit_report_expr_result(FilterXExpr *expr, FilterXObject *result, gboolean success)
{
  _report_expr_result(expr, result, success);
}

static void
_compound_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXCompoundExpr *self = (FilterXCompoundExpr *) s;
  gsize exprs_len = filterx_expr_list_get_length(&self->exprs);

  FilterXStaticType last_expr_type = FILTERX_STATIC_TYPE_UNKNOWN;
  for (gsize i = 0; i < exprs_len; i++)
    {
      FilterXExpr *child = filterx_expr_list_index(&self->exprs, i);
      const gchar *trace_label = child && child->expr_text ? child->expr_text : "(statement)";

      filterx_type_inference_trace_banner("===== statement %" G_GSIZE_FORMAT ": %s", i, trace_label);
      filterx_expr_infer_types(child, env);
      filterx_type_env_trace_dump(env, trace_label);
      last_expr_type = child ? child->static_type : FILTERX_STATIC_TYPE_UNKNOWN;
    }

  /* a break/done/drop short-circuit yields the implicit TRUE instead, see
   * _process_compound_result() */
  if (self->return_value_of_last_expr && exprs_len > 0)
    s->static_type = last_expr_type;
  else
    s->static_type = FILTERX_STATIC_TYPE_BOOLEAN;
}

typedef struct _FXCompoundExprExit
{
  FilterXIRSequence seq;
  FilterXIRValue result;
} FXCompoundExprExit;

static FXCompoundExprExit
_add_exit_releasing_result(FilterXJIT *jit, const gchar *name)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FXCompoundExprExit self;

  self.seq = filterx_jit_ir_add_new_sequence_to_block(jit, name, filterx_jit_ir_get_current_block(jit));
  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, self.seq);
  self.result = LLVMBuildPhi(ir, ffi->ptr_ty, "result");

  return self;
}

static void
_emit_exit_releasing_result(FilterXJIT *jit, FXCompoundExprExit *self, FilterXIRSequence next)
{
  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, self->seq);
  fx_jit_emit_object_unref(jit, self->result);
  LLVMBuildBr(filterx_jit_get_ir_builder(jit), next);
}

static void
_emit_report_expr_result(FilterXJIT *jit, FilterXExpr *child, FilterXIRValue result, gboolean success)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  LLVMTypeRef param_tys[] = { ffi->ptr_ty, ffi->ptr_ty, ffi->i32_ty };
  FilterXIRValue args[] =
  {
    fx_jit_emit_const_ptr(jit, child),
    result,
    LLVMConstInt(ffi->i32_ty, success, FALSE),
  };

  fx_jit_emit_extern_call(jit, "fx_jit_report_expr_result", ffi->void_ty, param_tys, args, 3);
}

static void
_emit_falsy_exit(FilterXJIT *jit, FilterXExpr *child, FilterXIRValue result, FXCompoundExprExit *falsy)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRSequence report = filterx_jit_ir_add_new_sequence_to_block(jit, "falsy",
                             filterx_jit_ir_get_current_block(jit));

  FilterXIRValue truthy = fx_jit_emit_object_truthy(jit, result);
  FilterXIRValue is_falsy = LLVMBuildICmp(ir, LLVMIntEQ, truthy, LLVMConstInt(ffi->i32_ty, 0, FALSE), "is_falsy");
  fx_jit_emit_exit_if(jit, is_falsy, report);
  FilterXIRSequence continue_seq = LLVMGetInsertBlock(ir);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, report);
  _emit_report_expr_result(jit, child, result, FALSE);
  LLVMAddIncoming(falsy->result, &result, &report, 1);
  LLVMBuildBr(ir, falsy->seq);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, continue_seq);
}

static void
_emit_trace(FilterXJIT *jit, FilterXExpr *child, FilterXIRValue result)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRSequence trace = filterx_jit_ir_add_new_sequence_to_block(jit, "trace",
                            filterx_jit_ir_get_current_block(jit));

  FilterXIRValue tracing = LLVMBuildLoad2(ir, ffi->i32_ty, fx_jit_emit_const_ptr(jit, &trace_flag), "trace_flag");
  FilterXIRValue is_tracing = LLVMBuildICmp(ir, LLVMIntNE, tracing, LLVMConstInt(ffi->i32_ty, 0, FALSE), "is_tracing");
  fx_jit_emit_exit_if(jit, is_tracing, trace);
  FilterXIRSequence continue_seq = LLVMGetInsertBlock(ir);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, trace);
  _emit_report_expr_result(jit, child, result, TRUE);
  LLVMBuildBr(ir, continue_seq);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, continue_seq);
}

static void
_emit_control_modifier_exit(FilterXJIT *jit, FilterXIRValue result, FXCompoundExprExit *stopped)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRSequence origin = LLVMGetInsertBlock(ir);

  FilterXIRValue modifier = filterx_jit_ir_load_member(jit, filterx_jit_ir_get_eval_context(jit),
                                                       G_STRUCT_OFFSET(FilterXEvalContext, eval_control_modifier),
                                                       ffi->i32_ty, "eval_control_modifier");
  FilterXIRValue is_set = LLVMBuildICmp(ir, LLVMIntNE, modifier, LLVMConstInt(ffi->i32_ty, FXC_UNSET, FALSE),
                                        "is_control_modifier_set");
  LLVMAddIncoming(stopped->result, &result, &origin, 1);
  fx_jit_emit_exit_if(jit, is_set, stopped->seq);
}

static void
_emit_statement(FilterXJIT *jit, FilterXExpr *child, FilterXIRValue result, FilterXIRSequence failed,
                FXCompoundExprExit *falsy, FXCompoundExprExit *stopped)
{
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);

  fx_jit_emit_exit_if(jit, LLVMBuildIsNull(ir, result, "is_null"), failed);
  if (!child->ignore_falsy_result)
    _emit_falsy_exit(jit, child, result, falsy);
  _emit_trace(jit, child, result);
  _emit_control_modifier_exit(jit, result, stopped);
}

static void
_emit_entry(FilterXJIT *jit, FilterXIRValue start_index, FilterXIRSequence *statements, gsize n,
            FilterXIRSequence past_the_end)
{
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);

  if (!start_index)
    {
      LLVMBuildBr(ir, n > 0 ? statements[0] : past_the_end);
      return;
    }

  FilterXIRValue entry = LLVMBuildSwitch(ir, start_index, past_the_end, n);
  for (gsize i = 0; i < n; i++)
    LLVMAddCase(entry, LLVMConstInt(LLVMTypeOf(start_index), i, FALSE), statements[i]);
}

static FilterXIRValue
_compile_statements(FilterXCompoundExpr *self, FilterXJIT *jit, FilterXIRValue start_index)
{
  FilterXJITFFI *ffi = filterx_jit_get_ffi(jit);
  FilterXIRBuilder ir = filterx_jit_get_ir_builder(jit);
  FilterXIRValue block = filterx_jit_ir_get_current_block(jit);
  FilterXIRSequence entry = LLVMGetInsertBlock(ir);

  FilterXIRSequence finish = filterx_jit_ir_add_new_sequence_to_block(jit, "finish", block);
  FilterXIRSequence failed = filterx_jit_ir_add_new_sequence_to_block(jit, "failed", block);
  FilterXIRSequence succeeded = filterx_jit_ir_add_new_sequence_to_block(jit, "succeeded", block);
  FXCompoundExprExit falsy = _add_exit_releasing_result(jit, "falsy_exit");
  FXCompoundExprExit stopped = _add_exit_releasing_result(jit, "stopped");

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, finish);
  FilterXIRValue compound_result = LLVMBuildPhi(ir, ffi->ptr_ty, "compound_result");

  gsize n = filterx_expr_list_get_length(&self->exprs);
  FilterXIRSequence *statements = g_newa(FilterXIRSequence, n);
  for (gsize i = 0; i < n; i++)
    {
      FilterXExpr *child = filterx_expr_list_index_fast(&self->exprs, i);
      statements[i] = filterx_jit_ir_add_new_sequence_to_block(jit, filterx_expr_get_text(child), block);
    }

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, entry);
  _emit_entry(jit, start_index, statements, n, succeeded);

  for (gsize i = 0; i < n; i++)
    {
      FilterXExpr *child = filterx_expr_list_index_fast(&self->exprs, i);
      gboolean is_last = i == n - 1;

      filterx_jit_ir_set_insert_point_to_sequence_tail(jit, statements[i]);

      if (child->lloc)
        filterx_jit_ir_set_source_location(jit, child->lloc->name ? : "<filterx>",
                                           child->lloc->first_line, child->lloc->first_column);

      FilterXIRValue result = filterx_expr_compile_or_eval(child, jit);
      _emit_statement(jit, child, result, failed, &falsy, &stopped);

      if (is_last && self->return_value_of_last_expr)
        {
          FilterXIRSequence completed = LLVMGetInsertBlock(ir);
          LLVMAddIncoming(compound_result, &result, &completed, 1);
          LLVMBuildBr(ir, finish);
        }
      else
        {
          fx_jit_emit_object_unref(jit, result);
          LLVMBuildBr(ir, is_last ? succeeded : statements[i + 1]);
        }
    }

  _emit_exit_releasing_result(jit, &falsy, failed);
  _emit_exit_releasing_result(jit, &stopped, succeeded);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, failed);
  FilterXIRValue no_result = LLVMConstNull(ffi->ptr_ty);
  LLVMAddIncoming(compound_result, &no_result, &failed, 1);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, succeeded);
  FilterXIRValue implicit_result = fx_jit_emit_boolean_new(jit, TRUE);
  LLVMAddIncoming(compound_result, &implicit_result, &succeeded, 1);
  LLVMBuildBr(ir, finish);

  filterx_jit_ir_set_insert_point_to_sequence_tail(jit, finish);
  return compound_result;
}

static FilterXIRValue
_compound_compile(FilterXExpr *s, FilterXJIT *jit)
{
  return _compile_statements((FilterXCompoundExpr *) s, jit, NULL);
}

FilterXIRValue
filterx_compound_expr_compile_ext(FilterXExpr *s, FilterXJIT *jit, FilterXIRValue start_index)
{
  return _compile_statements((FilterXCompoundExpr *) s, jit, start_index);
}

#endif

FilterXExpr *
filterx_compound_expr_new(gboolean return_value_of_last_expr)
{
  FilterXCompoundExpr *self = g_new0(FilterXCompoundExpr, 1);

  filterx_expr_init_instance(&self->super, "compound", FXE_READ);
  self->super.eval = _eval_compound;
  self->super.init = _init;
  self->super.walk_children = _compound_walk;
  self->super.free_fn = _free;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _compound_infer_types;
  self->super.compile = _compound_compile;
#endif
  self->return_value_of_last_expr = return_value_of_last_expr;
  filterx_expr_list_init(&self->exprs);

  return &self->super;
}

FilterXExpr *
filterx_compound_expr_new_va(gboolean return_value_of_last_expr, FilterXExpr *first, ...)
{
  FilterXExpr *s = filterx_compound_expr_new(return_value_of_last_expr);
  va_list va;

  va_start(va, first);
  FilterXExpr *arg = first;
  while (arg)
    {
      filterx_compound_expr_add_ref(s, arg);
      arg = va_arg(va, FilterXExpr *);
    }
  va_end(va);
  return s;
}
