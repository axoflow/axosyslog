/*
 * Copyright (c) 2025 Axoflow
 * Copyright (c) 2025 Balazs Scheidler <balazs.scheidler@axoflow.com>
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


#include "filterx/expr-break.h"
#include "filterx/expr-switch.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-primitive.h"

typedef struct _FilterXExprBreak
{
  FilterXExpr super;
  /* the switch this break leaves; not a reference, the switch owns the break */
  FilterXExpr *switch_expr;
} FilterXExprBreak;

static FilterXObject *
_eval_break(FilterXExpr *s)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  context->eval_control_modifier = FXC_BREAK;

  return filterx_boolean_new(TRUE);
}

static gboolean
_init(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXExprBreak *self = (FilterXExprBreak *) s;

  if (!self->switch_expr)
    {
      filterx_eval_push_error_static_info("Failed to initialize break", "break statement not within a switch");
      return FALSE;
    }

  return filterx_expr_init_method(s, cfg);
}

static gboolean
_break_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  return TRUE;
}

void
filterx_expr_break_set_switch(FilterXExpr *s, FilterXExpr *switch_expr)
{
  FilterXExprBreak *self = (FilterXExprBreak *) s;

  self->switch_expr = switch_expr;
}

#if SYSLOG_NG_ENABLE_JIT
static void
_break_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXExprBreak *self = (FilterXExprBreak *) s;

  if (self->switch_expr)
    filterx_switch_add_break_exit_types(self->switch_expr, env);
  filterx_expr_infer_types_boolean_result(s, env);
}
#endif

FilterXExpr *
filterx_expr_break(void)
{
  FilterXExprBreak *self = g_new0(FilterXExprBreak, 1);
  filterx_expr_init_instance(&self->super, FILTERX_EXPR_TYPE_NAME(break), FXE_CONTROL);
  self->super.init = _init;
  self->super.walk_children = _break_walk;
  self->super.eval = _eval_break;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _break_infer_types;
#endif

  return &self->super;
}

FILTERX_EXPR_DEFINE_TYPE(break);
