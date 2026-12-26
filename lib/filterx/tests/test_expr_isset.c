/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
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

#include <criterion/criterion.h>
#include <criterion/new/assert.h>
#include "libtest/cr_template.h"
#include "libtest/filterx-lib.h"

#include "filterx/expr-isset.h"
#include "filterx/expr-getattr.h"
#include "filterx/expr-get-subscript.h"
#include "filterx/expr-literal.h"
#include "filterx/filterx-eval.h"
#include "filterx/object-primitive.h"
#include "filterx/object-string.h"

#include "apphook.h"
#include "scratch-buffers.h"

static void
_assert_not_set_without_errors(FilterXExpr *operand)
{
  FilterXExpr *isset = filterx_isset_new(operand);
  cr_assert(filterx_expr_init(isset, configuration));

  FilterXObject *res = filterx_expr_eval(isset);
  cr_assert(not(zero(ptr, res)));
  cr_assert(filterx_object_is_type(res, &FILTERX_TYPE_NAME(boolean)));
  cr_assert_not(filterx_object_truthy(res));
  cr_assert(zero(int, filterx_eval_get_error_count()));

  filterx_object_unref(res);
  filterx_expr_deinit(isset, configuration);
  filterx_expr_unref(isset);
}

Test(expr_isset, test_isset_suppresses_the_error_of_a_failing_getattr_operand)
{
  _assert_not_set_without_errors(filterx_getattr_new(filterx_dummy_error_new("missing parent"),
                                                     filterx_string_new("key", -1)));
}

Test(expr_isset, test_isset_suppresses_the_error_of_a_failing_subscript_operand)
{
  _assert_not_set_without_errors(filterx_get_subscript_new(filterx_dummy_error_new("missing parent"),
                                                           filterx_literal_new(filterx_string_new("key", -1))));
}

Test(expr_isset, test_isset_suppresses_the_error_of_a_failing_subscript_key)
{
  _assert_not_set_without_errors(filterx_get_subscript_new(filterx_literal_new(filterx_test_dict_new()),
                                                           filterx_dummy_error_new("missing key")));
}

static void
setup(void)
{
  app_startup();
  init_libtest_filterx();
}

static void
teardown(void)
{
  scratch_buffers_explicit_gc();
  deinit_libtest_filterx();
  app_shutdown();
}

TestSuite(expr_isset, .init = setup, .fini = teardown);
