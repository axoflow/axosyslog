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

#ifndef FILTERX_EXPR_ATOMIC_H_INCLUDED
#define FILTERX_EXPR_ATOMIC_H_INCLUDED

#include "filterx/filterx-expr.h"

/*
 * Evaluates @body as a transaction: if @body succeeds, its changes are
 * kept and the expression is TRUE.  If it fails, all of its changes
 * (variables, the message) and its errors are dropped, and the expression
 * is FALSE.  This is the condition of an "if atomic { ... }".
 */
FilterXExpr *filterx_atomic_new(FilterXExpr *body);

FILTERX_EXPR_DECLARE_TYPE(atomic);

static inline gboolean
filterx_expr_is_atomic(FilterXExpr *expr)
{
  return expr && expr->type == FILTERX_EXPR_TYPE_NAME(atomic);
}

#endif
