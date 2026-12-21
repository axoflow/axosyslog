/*
 * Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
 * Copyright (c) 2026 Axoflow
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

#ifndef FILTERX_NAMED_BODY_H_INCLUDED
#define FILTERX_NAMED_BODY_H_INCLUDED

#include "filterx/filterx-expr.h"
#include "filterx/filterx-scope-var-layout.h"
#include "filterx/filterx-eval.h"

/*
 * A named body is a top-level filterx "name" { ... }; definition: a block
 * compiled once (with a layout of its own) and called from any number of
 * FilterX blocks as name().  A call evaluates the body in an atomic frame
 * of the caller, see filterx_eval_begin_atomic(): if the body succeeds its
 * changes are committed to the caller, otherwise they are discarded and the
 * call fails, keeping the errors of the body.  done in the body returns from
 * the call.
 */
typedef struct _FilterXNamedBody FilterXNamedBody;

gboolean filterx_named_body_define(GlobalConfig *cfg, const gchar *name, FilterXExpr *block, GError **error);
FilterXNamedBody *filterx_named_body_lookup(GlobalConfig *cfg, const gchar *name);

FilterXNamedBody *filterx_named_body_ref(FilterXNamedBody *self);
void filterx_named_body_unref(FilterXNamedBody *self);

/* a filterx pipe that references the body from a log path (filterx("name");)
 * runs it as its block: it is initialized along with the calls, and its
 * block and layout are valid while it is */
gboolean filterx_named_body_init(FilterXNamedBody *self, GlobalConfig *cfg);
void filterx_named_body_deinit(FilterXNamedBody *self, GlobalConfig *cfg);
FilterXExpr *filterx_named_body_get_block(FilterXNamedBody *self);
FilterXScopeVariableLayout *filterx_named_body_get_layout(FilterXNamedBody *self);

FilterXExpr *filterx_named_body_call_new(FilterXNamedBody *body);
gboolean filterx_expr_is_named_body_call(FilterXExpr *expr);
/* the variables a call may commit to its caller, their slots have to be in
 * the layout of the caller; valid once the call is initialized */
const FilterXVariableHandle *filterx_named_body_call_get_committed_handles(FilterXExpr *s, guint32 *num_handles);

/*
 * A call is identified by its site: the name of the body, and the index of
 * the call among the ones to the same body in the block of the caller, in
 * the order they appear in there.  Unlike the expression, that is the same
 * in the next configuration, unless the calls to the body in that block
 * change.
 *
 * filterx_named_body_index_calls() assigns the indexes once @block (that of
 * a filterx pipe, or a body) is initialized.  filterx_named_body_find_call()
 * returns the call in @block at a site, NULL if there is none.
 */
void filterx_named_body_index_calls(FilterXExpr *block);
FilterXExpr *filterx_named_body_find_call(FilterXExpr *block, const gchar *body_name, guint index);
FilterXNamedBody *filterx_named_body_call_get_body(FilterXExpr *s);
/* where the caller continues after the call, valid once initialized */
const FilterXEvalContinuation *filterx_named_body_call_get_continuation(FilterXExpr *s);

#endif
