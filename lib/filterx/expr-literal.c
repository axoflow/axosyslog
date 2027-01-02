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
#include "filterx/expr-literal.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-string.h"

typedef struct _FilterXLiteral
{
  FilterXExpr super;
  FilterXObject *object;
} FilterXLiteral;

FilterXObject *
filterx_literal_get_value(FilterXExpr *s)
{
  g_assert(filterx_expr_is_literal(s));
  FilterXLiteral *self = (FilterXLiteral *) s;

  return filterx_object_ref(self->object);
}

const gchar *
filterx_literal_key_expr_to_path_step(FilterXExpr *key_expr)
{
  /* the grammar really does hand us a NULL key expression, for the `expr[] = v` append form */
  if (!key_expr || !filterx_expr_is_literal(key_expr))
    return NULL;

  FilterXObject *literal = filterx_literal_get_value(key_expr);
  if (!literal)
    return NULL;

  const gchar *step = NULL;
  if (filterx_object_is_type_or_ref(literal, &FILTERX_TYPE_NAME(string)))
    step = filterx_access_path_intern_key(filterx_string_get_value_ref_and_assert_nul(literal, NULL));

  filterx_object_unref(literal);
  return step;
}

static FilterXObject *
_eval_literal(FilterXExpr *s)
{
  FilterXLiteral *self = (FilterXLiteral *) s;
  return filterx_object_ref(self->object);
}

/* a write through the frozen xref would change the literal itself */
static FilterXObject *
_eval_mutable_literal(FilterXExpr *s)
{
  FilterXLiteral *self = (FilterXLiteral *) s;
  return filterx_object_cow_fork2(filterx_object_ref(self->object), NULL);
}

static void
_free(FilterXExpr *s)
{
  FilterXLiteral *self = (FilterXLiteral *) s;
  filterx_object_unref(self->object);
  filterx_expr_free_method(s);
}

static gboolean
_literal_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  return TRUE;
}

#if SYSLOG_NG_ENABLE_JIT

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"

static void
_literal_infer_types(FilterXExpr *s, FilterXTypeEnv *env)
{
  FilterXLiteral *self = (FilterXLiteral *) s;
  s->static_type = filterx_static_type_from_object(self->object);
}

static FilterXIRValue
_literal_compile(FilterXExpr *s, FilterXJIT *jit)
{
  FilterXLiteral *self = (FilterXLiteral *) s;
  FilterXIRValue object = fx_jit_emit_object_ref(jit, fx_jit_emit_const_ptr(jit, self->object));

  if (filterx_object_is_ref(self->object))
    return fx_jit_emit_object_cow_fork2(jit, object);
  return object;
}

#endif

/* NOTE: takes the object reference */
void
filterx_literal_init_instance(FilterXLiteral *s, FilterXObject *object)
{
  FilterXLiteral *self = (FilterXLiteral *) s;

  filterx_expr_init_instance(&self->super, FILTERX_EXPR_TYPE_NAME(literal), FXE_READ);
  self->super.eval = filterx_object_is_ref(object) ? _eval_mutable_literal : _eval_literal;
  self->super.walk_children = _literal_walk;
  self->super.free_fn = _free;
#if SYSLOG_NG_ENABLE_JIT
  self->super.infer_types = _literal_infer_types;
  self->super.compile = _literal_compile;
#endif
  self->object = object;
}

/* NOTE: takes the object reference */
FilterXExpr *
filterx_literal_new(FilterXObject *object)
{
  FilterXLiteral *self = filterx_expr_alloc(FilterXLiteral);

  filterx_literal_init_instance(self, object);
  filterx_eval_freeze_object(&self->object);
  return &self->super;
}

FILTERX_EXPR_DEFINE_TYPE(literal);
