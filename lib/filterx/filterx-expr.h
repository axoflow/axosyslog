/*
 * Copyright (c) 2024 Axoflow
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

#ifndef FILTERX_EXPR_H_INCLUDED
#define FILTERX_EXPR_H_INCLUDED

#include "filterx/jit/jit.h"
#include "filterx/jit/ffi.h"
#include "filterx-object.h"
#include "filterx/filterx-access-path.h"
#include "filterx/filterx-type-inference.h"
#include "cfg-lexer.h"
#include "stats/stats-counter.h"

#define FXE_EFFECT_BITFIELD_SIZE 3
typedef enum
{
  /* reads variables */
  FXE_READ=0,
  /* writes to a variable: assigns it or changes its value in place.  A
   * function that changes one of its arguments must have it, too: a block
   * without this effect borrows the variables of its parent scopes, see
   * FX_VAR_PULL_BORROW. */
  FXE_WRITE=1 << 0,
  /* impacts the outside world, e.g. I/O, metrics, etc */
  FXE_WORLD=1 << 1,
  /* control flow change, e.g. break */
  FXE_CONTROL=1 << 2,
  FXE_MAX=FXE_CONTROL,
} FilterXEffect;

G_STATIC_ASSERT((1 << FXE_EFFECT_BITFIELD_SIZE) > FXE_MAX);

typedef gboolean (*FilterXExprWalkFunc)(FilterXExpr *parent, FilterXExpr **child, gpointer user_data);
/* changes @object in place and returns a new ref to it, or returns a
 * replacement for it; NULL on error */
typedef FilterXObject *(*FilterXExprUpdateFunc)(FilterXObject *object, gpointer user_data);

struct _FilterXExpr
{
  StatsCounterItem *eval_count;
  /* evaluate expression */
  FilterXObject *(*eval)(FilterXExpr *self);

  /* not thread-safe */
  guint32 ref_cnt;
guint32 ignore_falsy_result:1, suppress_from_trace:1, inited:1, optimized:1, statement:1, types_inferred:1, effects:
  FXE_EFFECT_BITFIELD_SIZE;

  /* not to be used except for FilterXMessageRef, replace any cached values
   * with the unmarshaled version */
  void (*_update_repr)(FilterXExpr *self, FilterXObject **new_repr);

  /* assign a new value to this expr */
  gboolean (*assign)(FilterXExpr *self, FilterXObject **new_value);
  /* read-modify-write: pass the object this expr names to @func and store
   * what @func returns if it is a replacement.  Returns the result of
   * @func. */
  FilterXObject *(*update)(FilterXExpr *self, FilterXExprUpdateFunc func, gpointer user_data);

  /* is the expression set? */
  gboolean (*is_set)(FilterXExpr *self);
  /* unset the expression */
  gboolean (*unset)(FilterXExpr *self);
  /* move the expression */
  FilterXObject *(*move)(FilterXExpr *self);

  gboolean (*init)(FilterXExpr *self, GlobalConfig *cfg);
  void (*deinit)(FilterXExpr *self, GlobalConfig *cfg);
  FilterXExpr *(*optimize)(FilterXExpr *self);
#if SYSLOG_NG_ENABLE_JIT
  FilterXIRValue (*compile)(FilterXExpr *self, FilterXJIT *jit);
  FilterXIRValue (*compile_assign)(FilterXExpr *self, FilterXJIT *jit, FilterXIRValue new_value);
  void (*infer_types)(FilterXExpr *self, FilterXTypeEnv *env);
#endif

  FilterXStaticType static_type;

  /* Fill in the location @self names; FALSE when it names none.  Reach it through
   * filterx_expr_get_path(), which is what initializes @path_out.
   *
   * A write node may name the location it writes, but only because the grammar reaches an
   * assignment from stmt_expr alone, so such a node is never the operand of a read. */
  gboolean (*get_path)(FilterXExpr *self, FilterXAccessPath *path_out);

  void (*free_fn)(FilterXExpr *self);

  gboolean (*walk_children)(FilterXExpr *self, FilterXExprWalkFunc f, gpointer user_data);
  gboolean (*init_child)(FilterXExpr *self, FilterXExpr *child, GlobalConfig *cfg);

  /* type of the expr, is not freed, assumed to be managed by something else
   * */

  const gchar *type;

  /* name associated with the expr (e.g.  function name), is not freed by
   * FilterXExpr, assumed to be managed by something else */
  const gchar *name;
  CFG_LTYPE *lloc;
  gchar *expr_text;
};

#define FILTERX_EXPR_TYPE_NAME(_type) filterx_expr_type_ ## _type

#define FILTERX_EXPR_DECLARE_TYPE(_type) \
  extern const gchar *FILTERX_EXPR_TYPE_NAME(_type);

#define FILTERX_EXPR_DEFINE_TYPE(_type) \
  const gchar *FILTERX_EXPR_TYPE_NAME(_type) = # _type

void _filterx_expr_propagate_to_error(FilterXExpr *self);

/*
 * Evaluate the expression and return the result as a FilterXObject.  The
 * result can either be a
 *
 *   1) raw representation (e.g.  a marshalled series of bytes + syslog-ng
 *      type hint encapsulated into a FilterXMessageValue)
 *
 *   2) typed representation (e.g.  a demarshalled object, something other
 *      than FilterXMessageValue, like FilterXJSON)
 *
 * If the caller is not ok with handling the raw representation, just use
 * filterx_expr_eval_typed() which will unmarshall any values before
 * returning them.
 */
static inline FilterXObject *
filterx_expr_eval(FilterXExpr *self)
{
#if SYSLOG_NG_ENABLE_DEBUG
  g_assert(self->inited);
#endif

  stats_counter_inc(self->eval_count);

  FilterXObject *result = self->eval(self);
  if (!result)
    {
      _filterx_expr_propagate_to_error(self);
      return NULL;
    }
  return result;
}

static inline gboolean
filterx_expr_has_effect(FilterXExpr *expr, FilterXEffect effect)
{
  return !!(expr->effects & effect);
}

/* TODO: this should be in FilterXObject, _update_repr() prevents that */
static inline FilterXObject *
filterx_expr_make_typed_object(FilterXExpr *self, FilterXObject *obj)
{
  if (!obj)
    return NULL;

  FilterXObject *unmarshalled = filterx_object_unmarshal(obj);

  if (!unmarshalled)
    {
      filterx_object_unref(obj);
      return NULL;
    }

  if (obj == unmarshalled)
    {
      filterx_object_unref(unmarshalled);
      return obj;
    }

  filterx_object_unref(obj);
  if (self->_update_repr)
    self->_update_repr(self, &unmarshalled);

  return unmarshalled;
}

/*
 * Evaluate the expression and return the result as a typed FilterXObject.
 * This function will call filterx_expr_eval() and then unmarshal the result
 * so the result is always a typed object.
 */
static inline FilterXObject *
filterx_expr_eval_typed(FilterXExpr *self)
{
  FilterXObject *result = filterx_expr_eval(self);
  return filterx_expr_make_typed_object(self, result);
}

static inline gboolean
filterx_expr_assign(FilterXExpr *self, FilterXObject **new_value)
{
  if (self->assign)
    return self->assign(self, new_value);
  return FALSE;
}

static inline FilterXObject *
filterx_expr_update(FilterXExpr *self, FilterXExprUpdateFunc func, gpointer user_data)
{
  if (self->update)
    return self->update(self, func, user_data);
  return NULL;
}

static inline gboolean
filterx_expr_is_set(FilterXExpr *self)
{
  if (self->is_set)
    return self->is_set(self);
  return FALSE;
}

static inline gboolean
filterx_expr_unset(FilterXExpr *self)
{
  if (self->unset)
    return self->unset(self);
  return FALSE;
}

static inline FilterXObject *
filterx_expr_move(FilterXExpr *self)
{
  if (self->move)
    return self->move(self);
  return NULL;
}

static inline gboolean
filterx_expr_unset_available(FilterXExpr *self)
{
  return self->unset != NULL;
}


/* move() method is always available a default implementation is derived
 * from FilterXExpr, but we also need the unset() method in the generic one. */
static inline gboolean
filterx_expr_move_available(FilterXExpr *self)
{
  return filterx_expr_unset_available(self) && self->move != NULL;
}

void filterx_expr_set_location(FilterXExpr *self, CfgLexer *lexer, CFG_LTYPE *lloc);
void filterx_expr_set_location_with_text(FilterXExpr *self, CFG_LTYPE *lloc, const gchar *text);
EVTTAG *filterx_expr_format_location_tag(FilterXExpr *self);
GString *filterx_expr_format_location(FilterXExpr *self);
const gchar *filterx_expr_get_text(FilterXExpr *self);
FilterXExpr *filterx_expr_optimize(FilterXExpr *self);
void filterx_expr_init_instance(FilterXExpr *self, const gchar *type, FilterXEffect effects);
FilterXExpr *filterx_expr_new(void);
FilterXExpr *filterx_expr_ref(FilterXExpr *self);
void filterx_expr_unref(FilterXExpr *self);
FilterXObject *filterx_expr_update_method(FilterXExpr *self, FilterXExprUpdateFunc func, gpointer user_data);
void filterx_expr_free_method(FilterXExpr *self);

gboolean filterx_expr_init_method(FilterXExpr *self, GlobalConfig *cfg);
void filterx_expr_deinit_method(FilterXExpr *self, GlobalConfig *cfg);

gboolean filterx_expr_init(FilterXExpr *self, GlobalConfig *cfg);
void filterx_expr_deinit(FilterXExpr *self, GlobalConfig *cfg);

void filterx_expr_infer_types_default(FilterXExpr *self, FilterXTypeEnv *env);
void filterx_expr_infer_types_boolean_result(FilterXExpr *self, FilterXTypeEnv *env);
void filterx_expr_infer_types_from_path(FilterXExpr *self, FilterXTypeEnv *env);

static inline gboolean
filterx_expr_visit(FilterXExpr *self, FilterXExpr **expr, FilterXExprWalkFunc f, gpointer user_data)
{
  return f(self, expr, user_data);
}

static inline gboolean
filterx_expr_init_child(FilterXExpr *self, FilterXExpr *child, GlobalConfig *cfg)
{
  if (self->init_child)
    return self->init_child(self, child, cfg);
  return filterx_expr_init(child, cfg);
}

static inline gboolean
filterx_expr_walk_children(FilterXExpr *self, FilterXExprWalkFunc f, gpointer user_data)
{
  if (!self)
    return TRUE;

  g_assert(self->walk_children);

  return self->walk_children(self, f, user_data);
}

static inline gboolean
filterx_expr_get_path(FilterXExpr *self, FilterXAccessPath *path_out)
{
  filterx_access_path_init(path_out);

  if (!self || !self->get_path)
    return FALSE;

  return self->get_path(self, path_out);
}

static inline void
filterx_expr_assert_types_inferred(FilterXExpr *self)
{
  /* an un-inferred node reads as UNKNOWN and never devirtualizes */
  g_assert(self->types_inferred);
}

/* TODO partialJIT: remove once all expressions implement compile() */
static inline gboolean
filterx_expr_can_compile(FilterXExpr *self)
{
#if SYSLOG_NG_ENABLE_JIT
  return self && !!self->compile;
#else
  return FALSE;
#endif
}

static inline FilterXIRValue
filterx_expr_compile(FilterXExpr *self, FilterXJIT *jit)
{
#if SYSLOG_NG_ENABLE_JIT
  g_assert(self && self->compile);
  filterx_expr_assert_types_inferred(self);

  FilterXIRValue result = self->compile(self, jit);

  return fx_jit_emit_expr_propagate_to_error_if_null(jit, self, result);
#else
  g_assert_not_reached();
#endif
}

/* TODO partialJIT: remove once all expressions implement compile_assign() */
static inline gboolean
filterx_expr_can_compile_assign(FilterXExpr *self)
{
#if SYSLOG_NG_ENABLE_JIT
  return self && !!self->compile_assign;
#else
  return FALSE;
#endif
}

static inline FilterXIRValue
filterx_expr_compile_assign(FilterXExpr *self, FilterXJIT *jit, FilterXIRValue new_value)
{
#if SYSLOG_NG_ENABLE_JIT
  g_assert(self && self->compile_assign);
  filterx_expr_assert_types_inferred(self);

  return self->compile_assign(self, jit, new_value);
#else
  g_assert_not_reached();
#endif
}

static inline FilterXIRValue
filterx_expr_compile_typed(FilterXExpr *self, FilterXJIT *jit)
{
#if SYSLOG_NG_ENABLE_JIT
  g_assert(self && self->compile);
  filterx_expr_assert_types_inferred(self);

  FilterXIRValue result = self->compile(self, jit);

  return fx_jit_emit_expr_make_typed_object(jit, self, result);
#else
  g_assert_not_reached();
#endif
}

/* TODO partialJIT: remove once all expressions implement compile() */
static inline FilterXIRValue
filterx_expr_compile_or_eval(FilterXExpr *self, FilterXJIT *jit)
{
  if (filterx_expr_can_compile(self))
    return filterx_expr_compile(self, jit);

  return fx_jit_emit_expr_eval(jit, self);
}

static inline FilterXIRValue
filterx_expr_compile_or_eval_typed(FilterXExpr *self, FilterXJIT *jit)
{
  if (filterx_expr_can_compile(self))
    return filterx_expr_compile_typed(self, jit);

  return fx_jit_emit_expr_eval_typed(jit, self);
}

typedef struct _FilterXUnaryOp
{
  FilterXExpr super;
  FilterXExpr *operand;
} FilterXUnaryOp;

gboolean filterx_unary_op_init_method(FilterXExpr *s, GlobalConfig *cfg);
void filterx_unary_op_deinit_method(FilterXExpr *s, GlobalConfig *cfg);
void filterx_unary_op_free_method(FilterXExpr *s);
void filterx_unary_op_init_instance(FilterXUnaryOp *self, const gchar *name, FilterXEffect effects,
                                    FilterXExpr *operand);

typedef struct _FilterXBinaryOp
{
  FilterXExpr super;
  FilterXExpr *lhs, *rhs;
} FilterXBinaryOp;

gboolean filterx_binary_op_init_method(FilterXExpr *s, GlobalConfig *cfg);
void filterx_binary_op_deinit_method(FilterXExpr *s, GlobalConfig *cfg);
void filterx_binary_op_free_method(FilterXExpr *s);
void filterx_binary_op_init_instance(FilterXBinaryOp *self, const gchar *name, FilterXEffect effects,
                                     FilterXExpr *lhs, FilterXExpr *rhs);

#endif
