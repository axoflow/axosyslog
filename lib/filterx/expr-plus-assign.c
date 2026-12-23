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
#include "expr-literal-container.h"
#include "filterx-eval.h"
#include "filterx-mapping.h"

/* the most elements of a literal dict that "mapping += {...}" sets
 * without building the dict */
#define PLUS_ASSIGN_LITERAL_DICT_MAX 16

typedef struct FilterXOperatorPlusAssign
{
  FilterXBinaryOp super;
  gboolean literal_dict_rhs;
} FilterXOperatorPlusAssign;

typedef struct
{
  FilterXObject *keys[PLUS_ASSIGN_LITERAL_DICT_MAX];
  FilterXObject *values[PLUS_ASSIGN_LITERAL_DICT_MAX];
  gssize len;
} LiteralDictElements;

static FilterXObject *
_add_inplace(FilterXObject *object, gpointer user_data)
{
  FilterXObject *value = (FilterXObject *) user_data;

  return filterx_object_add_inplace(object, value);
}

/* only a mapping takes a dict, so anything else is an error */
static FilterXObject *
_set_elements(FilterXObject *object, gpointer user_data)
{
  LiteralDictElements *elements = (LiteralDictElements *) user_data;

  if (!filterx_object_is_type_or_ref(object, &FILTERX_TYPE_NAME(mapping)))
    {
      filterx_eval_push_error_info_printf("Failed to add to object",
                                          "a dict can only be added to a mapping, got: %s",
                                          filterx_object_get_type_name(object));
      return NULL;
    }

  for (gssize i = 0; i < elements->len; i++)
    {
      FilterXObject *value = filterx_object_cow_fork2(filterx_object_ref(elements->values[i]), NULL);
      gboolean success = filterx_object_set_subscript(object, elements->keys[i], &value);
      filterx_object_unref(value);
      if (!success)
        return NULL;
    }
  return filterx_object_ref(object);
}

/* "mapping += {...}": the same as merging the dict the literal evaluates
 * to, but the elements are set on the mapping one by one, without building
 * that dict first.  The elements are all evaluated before the first one is
 * set, as with the dict. */
static FilterXObject *
_eval_plus_assign_literal_dict(FilterXOperatorPlusAssign *self)
{
  LiteralDictElements elements;

  elements.len = filterx_literal_dict_eval_elements(self->super.rhs, elements.keys, elements.values,
                                                    G_N_ELEMENTS(elements.keys));
  if (elements.len < 0)
    return NULL;

  FilterXObject *result = filterx_expr_update(self->super.lhs, _set_elements, &elements);

  for (gssize i = 0; i < elements.len; i++)
    {
      filterx_object_unref(elements.keys[i]);
      filterx_object_unref(elements.values[i]);
    }
  return result;
}

static FilterXObject *
_eval_plus_assign(FilterXExpr *s)
{
  FilterXOperatorPlusAssign *self = (FilterXOperatorPlusAssign *) s;

  if (self->literal_dict_rhs)
    return _eval_plus_assign_literal_dict(self);

  FilterXObject *rhs_object = filterx_expr_eval_typed(self->super.rhs);
  if (!rhs_object)
    {
      return NULL;
    }

  FilterXObject *res = filterx_expr_update(self->super.lhs, _add_inplace, rhs_object);
  filterx_object_unref(rhs_object);
  return res;
}

static gboolean
_init(FilterXExpr *s, GlobalConfig *cfg)
{
  FilterXOperatorPlusAssign *self = (FilterXOperatorPlusAssign *) s;

  if (!filterx_expr_init_method(s, cfg))
    return FALSE;

  /* optimize has run by now: a literal dict without runtime elements has
   * become a plain literal and takes the generic path */
  self->literal_dict_rhs = filterx_expr_is_literal_dict(self->super.rhs) &&
                           filterx_literal_container_len(self->super.rhs) <= PLUS_ASSIGN_LITERAL_DICT_MAX;
  return TRUE;
}

#if SYSLOG_NG_ENABLE_JIT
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
  self->super.super.init = _init;
#if SYSLOG_NG_ENABLE_JIT
  self->super.super.infer_types = _plus_assign_infer_types;
#endif
  self->super.super.ignore_falsy_result = TRUE;

  return &self->super.super;
}
