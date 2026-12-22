/*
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

#include <criterion/criterion.h>
#include "libtest/filterx-lib.h"
#include "libtest/mock-logpipe.h"

#include "filterx/func-aggregate.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-pipe.h"
#include "filterx/expr-literal.h"
#include "filterx/expr-compound.h"
#include "filterx/expr-function.h"
#include "filterx/object-primitive.h"
#include "filterx/object-null.h"
#include "filterx/object-string.h"
#include "filterx/object-dict.h"
#include "filterx/object-extractor.h"
#include "filterx/filterx-sequence.h"
#include "filterx/expr-variable.h"
#include "filterx/expr-assign.h"
#include "filterx/filterx-scope.h"
#include "filterx/filterx-parser.h"
#include "filterx/filterx-named-body.h"

#include "apphook.h"
#include "scratch-buffers.h"
#include "logpipe.h"
#include "logmsg/logmsg.h"
#include "cfg.h"

/* a values_expr stand-in that counts how many times it actually got
 * evaluated, to prove replay skips it entirely (see
 * test_replay_does_not_reevaluate_arguments below). */
typedef struct
{
  FilterXExpr super;
  gint *eval_count;
} CountingValuesExpr;

static FilterXObject *
_counting_values_expr_eval(FilterXExpr *s)
{
  CountingValuesExpr *self = (CountingValuesExpr *) s;
  (*self->eval_count)++;

  FilterXObject *values_dict = filterx_dict_new();
  FILTERX_STRING_DECLARE_ON_STACK(count_key, "count", -1);
  FilterXObject *count_value = filterx_integer_new(1);
  cr_assert(filterx_object_set_subscript(values_dict, count_key, &count_value));
  filterx_object_unref(count_value);
  FILTERX_STRING_CLEAR_FROM_STACK(count_key);
  return values_dict;
}

static gboolean
_counting_values_expr_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  return TRUE;
}

static FilterXExpr *
_counting_values_expr_new(gint *eval_count)
{
  CountingValuesExpr *self = g_new0(CountingValuesExpr, 1);

  filterx_expr_init_instance(&self->super, "test-counting-values", FXE_READ);
  self->super.eval = _counting_values_expr_eval;
  self->super.walk_children = _counting_values_expr_walk;
  self->eval_count = eval_count;
  return &self->super;
}

/* a values_expr stand-in that hands back a scripted sequence of dicts, one
 * per evaluation, so a test can drive what each successive message brings
 * into the group (see test_merge_failure_discards_the_whole_context below). */
typedef struct
{
  FilterXExpr super;
  GPtrArray *scripted_values;
  guint next;
} ScriptedValuesExpr;

static FilterXObject *
_scripted_values_expr_eval(FilterXExpr *s)
{
  ScriptedValuesExpr *self = (ScriptedValuesExpr *) s;

  cr_assert_lt(self->next, self->scripted_values->len, "scripted values exhausted");
  return filterx_object_ref(g_ptr_array_index(self->scripted_values, self->next++));
}

static gboolean
_scripted_values_expr_walk(FilterXExpr *s, FilterXExprWalkFunc f, gpointer user_data)
{
  return TRUE;
}

static void
_scripted_values_expr_free(FilterXExpr *s)
{
  ScriptedValuesExpr *self = (ScriptedValuesExpr *) s;

  g_ptr_array_free(self->scripted_values, TRUE);
  filterx_expr_free_method(s);
}

/* takes ownership of each dict in @scripted_values (NULL terminated) */
static FilterXExpr *
_scripted_values_expr_new(FilterXObject *scripted_values, ...)
{
  ScriptedValuesExpr *self = g_new0(ScriptedValuesExpr, 1);

  filterx_expr_init_instance(&self->super, "test-scripted-values", FXE_READ);
  self->super.eval = _scripted_values_expr_eval;
  self->super.walk_children = _scripted_values_expr_walk;
  self->super.free_fn = _scripted_values_expr_free;
  self->scripted_values = g_ptr_array_new_with_free_func((GDestroyNotify) filterx_object_unref);

  va_list va;
  va_start(va, scripted_values);
  for (FilterXObject *value = scripted_values; value; value = va_arg(va, FilterXObject *))
    g_ptr_array_add(self->scripted_values, value);
  va_end(va);

  return &self->super;
}

static FilterXObject *
_new_count_values_dict(FilterXObject *count_value)
{
  FilterXObject *values_dict = filterx_dict_new();
  FILTERX_STRING_DECLARE_ON_STACK(count_key, "count", -1);
  cr_assert(filterx_object_set_subscript(values_dict, count_key, &count_value));
  filterx_object_unref(count_value);
  FILTERX_STRING_CLEAR_FROM_STACK(count_key);
  return values_dict;
}

static FilterXExpr *
_new_aggregate_with_values_expr(const gchar *key, gint64 timeout, FilterXExpr *values_expr)
{
  GList *args = NULL;

  args = g_list_append(args, filterx_function_arg_new("key", filterx_literal_new(filterx_string_new(key, -1))));
  args = g_list_append(args, filterx_function_arg_new("values", values_expr));
  args = g_list_append(args, filterx_function_arg_new("timeout", filterx_literal_new(filterx_integer_new(timeout))));

  GError *args_err = NULL;
  GError *err = NULL;
  FilterXExpr *agg = filterx_function_aggregate_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);
  cr_assert_not_null(agg);
  return agg;
}

static FilterXExpr *
_new_aggregate_with_counting_values(const gchar *key, gint64 timeout, gint *values_eval_count)
{
  GList *args = NULL;

  args = g_list_append(args, filterx_function_arg_new("key", filterx_literal_new(filterx_string_new(key, -1))));
  args = g_list_append(args, filterx_function_arg_new("values", _counting_values_expr_new(values_eval_count)));
  args = g_list_append(args, filterx_function_arg_new("timeout", filterx_literal_new(filterx_integer_new(timeout))));

  GError *args_err = NULL;
  GError *err = NULL;
  FilterXExpr *agg = filterx_function_aggregate_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);
  cr_assert_not_null(agg);
  return agg;
}

static FilterXExpr *
_new_aggregate(const gchar *key, gint64 count, gint64 timeout)
{
  GList *args = NULL;

  args = g_list_append(args, filterx_function_arg_new("key", filterx_literal_new(filterx_string_new(key, -1))));

  FilterXObject *values_dict = filterx_dict_new();
  FILTERX_STRING_DECLARE_ON_STACK(count_key, "count", -1);
  FilterXObject *count_value = filterx_integer_new(count);
  cr_assert(filterx_object_set_subscript(values_dict, count_key, &count_value));
  filterx_object_unref(count_value);
  FILTERX_STRING_CLEAR_FROM_STACK(count_key);
  args = g_list_append(args, filterx_function_arg_new("values", filterx_literal_new(values_dict)));

  args = g_list_append(args, filterx_function_arg_new("timeout", filterx_literal_new(filterx_integer_new(timeout))));

  GError *args_err = NULL;
  GError *err = NULL;
  FilterXExpr *agg = filterx_function_aggregate_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);
  cr_assert_not_null(agg);
  return agg;
}

static FilterXExpr *
_new_aggregate_with_id(const gchar *key, gint64 count, gint64 timeout, const gchar *id)
{
  GList *args = NULL;

  args = g_list_append(args, filterx_function_arg_new("key", filterx_literal_new(filterx_string_new(key, -1))));

  FilterXObject *values_dict = filterx_dict_new();
  FILTERX_STRING_DECLARE_ON_STACK(count_key, "count", -1);
  FilterXObject *count_value = filterx_integer_new(count);
  cr_assert(filterx_object_set_subscript(values_dict, count_key, &count_value));
  filterx_object_unref(count_value);
  FILTERX_STRING_CLEAR_FROM_STACK(count_key);
  args = g_list_append(args, filterx_function_arg_new("values", filterx_literal_new(values_dict)));

  args = g_list_append(args, filterx_function_arg_new("timeout", filterx_literal_new(filterx_integer_new(timeout))));
  args = g_list_append(args, filterx_function_arg_new("id", filterx_literal_new(filterx_string_new(id, -1))));

  GError *args_err = NULL;
  GError *err = NULL;
  FilterXExpr *agg = filterx_function_aggregate_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);
  cr_assert_not_null(agg);
  return agg;
}

static FilterXObject *
_new_field_aggregators_dict(const gchar *explicit_sum_func, const gchar *replaced_func)
{
  FilterXObject *dict = filterx_dict_new();

  FILTERX_STRING_DECLARE_ON_STACK(explicit_sum_key, "explicit_sum", -1);
  FilterXObject *explicit_sum_value = filterx_string_new(explicit_sum_func, -1);
  cr_assert(filterx_object_set_subscript(dict, explicit_sum_key, &explicit_sum_value));
  filterx_object_unref(explicit_sum_value);
  FILTERX_STRING_CLEAR_FROM_STACK(explicit_sum_key);

  FILTERX_STRING_DECLARE_ON_STACK(replaced_key, "replaced", -1);
  FilterXObject *replaced_value = filterx_string_new(replaced_func, -1);
  cr_assert(filterx_object_set_subscript(dict, replaced_key, &replaced_value));
  filterx_object_unref(replaced_value);
  FILTERX_STRING_CLEAR_FROM_STACK(replaced_key);

  return dict;
}

static FilterXExpr *
_new_aggregate_with_average_field(const gchar *key, gint64 count, gint64 timeout)
{
  GList *args = NULL;

  args = g_list_append(args, filterx_function_arg_new("key", filterx_literal_new(filterx_string_new(key, -1))));

  FilterXObject *values_dict = filterx_dict_new();
  FILTERX_STRING_DECLARE_ON_STACK(count_key, "count", -1);
  FilterXObject *count_value = filterx_integer_new(count);
  cr_assert(filterx_object_set_subscript(values_dict, count_key, &count_value));
  filterx_object_unref(count_value);
  args = g_list_append(args, filterx_function_arg_new("values", filterx_literal_new(values_dict)));

  FilterXObject *aggregators_dict = filterx_dict_new();
  FilterXObject *average_value = filterx_string_new("average", -1);
  cr_assert(filterx_object_set_subscript(aggregators_dict, count_key, &average_value));
  filterx_object_unref(average_value);
  FILTERX_STRING_CLEAR_FROM_STACK(count_key);
  args = g_list_append(args, filterx_function_arg_new("aggregators", filterx_literal_new(aggregators_dict)));

  args = g_list_append(args, filterx_function_arg_new("timeout", filterx_literal_new(filterx_integer_new(timeout))));

  GError *args_err = NULL;
  GError *err = NULL;
  FilterXExpr *agg = filterx_function_aggregate_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);
  cr_assert_not_null(agg);
  return agg;
}

static FilterXExpr *
_new_aggregate_with_close_literal(const gchar *key, gint64 count, gint64 timeout, gboolean close)
{
  GList *args = NULL;

  args = g_list_append(args, filterx_function_arg_new("key", filterx_literal_new(filterx_string_new(key, -1))));

  FilterXObject *values_dict = filterx_dict_new();
  FILTERX_STRING_DECLARE_ON_STACK(count_key, "count", -1);
  FilterXObject *count_value = filterx_integer_new(count);
  cr_assert(filterx_object_set_subscript(values_dict, count_key, &count_value));
  filterx_object_unref(count_value);
  FILTERX_STRING_CLEAR_FROM_STACK(count_key);
  args = g_list_append(args, filterx_function_arg_new("values", filterx_literal_new(values_dict)));

  args = g_list_append(args, filterx_function_arg_new("timeout", filterx_literal_new(filterx_integer_new(timeout))));
  args = g_list_append(args, filterx_function_arg_new("close", filterx_literal_new(filterx_boolean_new(close))));

  GError *args_err = NULL;
  GError *err = NULL;
  FilterXExpr *agg = filterx_function_aggregate_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);
  cr_assert_not_null(agg);
  return agg;
}

/* a real LogFilterXPipe, so the pipe of a snapshot is safe to use wherever
 * production code assumes that (e.g. log_filterx_pipe_resume_and_forward()).
 * Its own (trivial, unrelated) block doesn't matter for these tests. */
static LogPipe *
_new_owner_pipe(void)
{
  LogPipe *owner_pipe = log_filterx_pipe_new(filterx_literal_new(filterx_boolean_new(TRUE)), configuration);
  cr_assert(log_pipe_init(owner_pipe));
  return owner_pipe;
}

/* a filterx pipe running @block (taken over) at @expr_path of the running
 * configuration, as the cfg-tree places it: a resume after a reload looks
 * the pipe up there, see log_filterx_pipe_resume_and_forward() */
static LogPipe *
_new_placed_pipe_of_block(FilterXExpr *block, const gchar *expr_path)
{
  LogPipe *pipe = log_filterx_pipe_new(block, configuration);
  pipe->expr_path = g_strdup(expr_path);

  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);
  cr_assert(log_pipe_init(pipe));
  filterx_eval_set_context(standing_context);

  g_ptr_array_add(configuration->tree.initialized_pipes, log_pipe_ref(pipe));
  return pipe;
}

static void
_unplace_pipe(LogPipe *pipe)
{
  cr_assert(g_ptr_array_remove(configuration->tree.initialized_pipes, pipe));
  log_pipe_unref(pipe);
}

/* the evaluations of the test run as if @owner_pipe was evaluating them,
 * like log_filterx_pipe_queue() does: a snapshot keeps the pipe to forward
 * the replayed message to */
static void
_evaluate_in_pipe(LogPipe *owner_pipe)
{
  filterx_eval_get_context()->pipe = owner_pipe;
}

/* mimics a compound with @agg as its only statement: make a continuation
 * available for agg's own init() via filterx_eval_get_continuation() */
static void
_init_aggregate_as_sole_statement(FilterXExpr *agg, LogPipe *owner_pipe)
{
  FilterXEvalContext *ctx = filterx_eval_get_context();
  FilterXEvalContinuation continuation = { .statement_expr = agg };

  _evaluate_in_pipe(owner_pipe);
  ctx->continuation = &continuation;
  ctx->suspendable_expr = agg;
  cr_assert(filterx_expr_init(agg, configuration));
  ctx->continuation = NULL;
  ctx->suspendable_expr = NULL;
}

/* mimics LogFilterXPipe's init when its block is a FilterXCompoundExpr: it
 * is expr-compound.c's init_child override that must hand @agg (one of
 * possibly several statements) a continuation of its own by the time agg's
 * own init() runs. */
static void
_init_compound_as_top_level_block(FilterXExpr *compound, LogPipe *owner_pipe)
{
  _evaluate_in_pipe(owner_pipe);
  cr_assert(filterx_expr_init(compound, configuration));
}

/* aggregate() returns a (status, values) tuple; these two just make the
 * tests below read naturally. */
static void
_assert_result_status(FilterXObject *result, const gchar *expected_status)
{
  FilterXObject *status_obj = filterx_sequence_get_subscript(result, 0);
  cr_assert_not_null(status_obj);
  cr_assert_str_eq(filterx_string_get_value_as_cstr(status_obj), expected_status);
  filterx_object_unref(status_obj);
}

static FilterXObject *
_result_values(FilterXObject *result)
{
  return filterx_sequence_get_subscript(result, 1);
}

static gint64
_extract_int_field(FilterXObject *values, const gchar *name)
{
  FILTERX_STRING_DECLARE_ON_STACK(field_key, name, -1);
  gint64 value = -1;
  FilterXObject *field_value = filterx_object_get_subscript(values, field_key);
  cr_assert(filterx_object_extract_integer(field_value, &value));
  filterx_object_unref(field_value);
  FILTERX_STRING_CLEAR_FROM_STACK(field_key);
  return value;
}

/* Evaluates @expr for a message of its own, in an evaluation context of its
 * own, the way a pipeline does: the snapshot of a timeout write protects the
 * message it was taken of, so successive messages can't share the standing
 * context of the tests.  Errors go with the context, @error_reported tells
 * whether there was one. */
static FilterXObject *
_eval_for_new_message(FilterXExpr *expr, gboolean *error_reported)
{
  FilterXEvalContext *standing_context = filterx_eval_get_context();
  LogMessage *msg = log_msg_new_empty();
  FilterXEvalContext eval_context;
  FilterXObject *result = NULL;

  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, standing_context, msg, NULL)
  {
    eval_context.allocator = NULL;
    eval_context.pipe = standing_context->pipe;
    result = filterx_expr_eval(expr);
    if (error_reported)
      *error_reported = filterx_eval_get_last_error() != NULL;
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);

  log_msg_unref(msg);
  return result;
}

/* end-to-end scenarios (message ordering, timer firing, per-field
 * aggregator selection, the "closed"/"timeout"/"absorbed" status
 * transitions as observed via syslog-ng) are covered by
 * tests/light/functional_tests/filterx/test_filterx_aggregate.py.  The
 * tests below stick to internals that are only observable from inside the
 * process: object aliasing, argument re-evaluation, and lifecycle safety. */

Test(func_aggregate, test_result_is_a_snapshot_unaffected_by_later_merges)
{
  FilterXExpr *agg = _new_aggregate("snapshotkey", 1, 60);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  /* message #1: snapshot the returned values dict, but keep holding onto it
   * (mimicking a caller still reading it after aggregate() returned,
   * possibly from another thread's message #2 evaluation) */
  FilterXObject *result1 = filterx_expr_eval(agg);
  cr_assert_not_null(result1);
  FilterXObject *values1 = _result_values(result1);

  FILTERX_STRING_DECLARE_ON_STACK(count_key, "count", -1);
  gint64 count1 = -1;
  cr_assert(filterx_object_extract_integer(filterx_object_get_subscript(values1, count_key), &count1));
  cr_assert_eq(count1, 1);

  /* message #2 for the same key: merges into the same group */
  FilterXObject *result2 = filterx_expr_eval(agg);
  cr_assert_not_null(result2);
  FilterXObject *values2 = _result_values(result2);
  gint64 count2 = -1;
  cr_assert(filterx_object_extract_integer(filterx_object_get_subscript(values2, count_key), &count2));
  cr_assert_eq(count2, 2);

  /* the whole point: values1, obtained before message #2 was merged, must
   * still read as it did at the time it was returned -- if aggregate()
   * handed out entry->values itself instead of a copy, this would now
   * read 2 as well */
  count1 = -1;
  cr_assert(filterx_object_extract_integer(filterx_object_get_subscript(values1, count_key), &count1));
  cr_assert_eq(count1, 1);

  FILTERX_STRING_CLEAR_FROM_STACK(count_key);
  filterx_object_unref(values1);
  filterx_object_unref(values2);
  filterx_object_unref(result1);
  filterx_object_unref(result2);

  filterx_expr_deinit(agg, configuration);
  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
}

Test(func_aggregate, test_deinit_drains_pending_entries_without_crashing)
{
  FilterXExpr *agg = _new_aggregate("otherkey", 1, 60);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  FilterXObject *result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  filterx_object_unref(result);

  /* deinit must safely unregister the still-pending timer, without ever
   * firing/replaying it */
  filterx_expr_deinit(agg, configuration);

  cr_assert_eq(sink->captured_messages->len, 0);

  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
}

/* with "id" set, deinit() must hand the shared state to configuration's
 * PersistConfig instead of draining it, and a *new* aggregate() expr
 * constructed with the same id must pick it back up in init() -- this is
 * what makes state survive a config reload instead of starting fresh.
 * There's no real GlobalConfig reload machinery available at the unit
 * test level, so this simulates one directly: create a PersistConfig on
 * the shared `configuration`, deinit the "old" instance (which stores
 * into it), then init a "new" instance with the same id (which fetches
 * from it) -- exactly what main_loop_reload_config_apply() does around
 * cfg_deinit(old)/cfg_init(new). */
Test(func_aggregate, test_shared_state_survives_a_simulated_reload_when_id_is_set)
{
  cr_assert_null(configuration->persist);
  configuration->persist = persist_config_new();

  FilterXExpr *agg1 = _new_aggregate_with_id("reloadkey", 1, 60, "myagg");

  LogPipeMock *sink1 = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink1->super));
  LogPipe *owner_pipe1 = _new_owner_pipe();
  owner_pipe1->expr_path = g_strdup("source(s)>log");
  log_pipe_append(owner_pipe1, &sink1->super);

  _init_aggregate_as_sole_statement(agg1, owner_pipe1);

  FilterXObject *result1 = filterx_expr_eval(agg1);
  cr_assert_not_null(result1);
  filterx_object_unref(result1);

  /* simulate a reload: deinit'ing agg1 with "id" set must persist its
   * shared state instead of draining it */
  filterx_expr_deinit(agg1, configuration);
  filterx_expr_unref(agg1);
  log_pipe_deinit(owner_pipe1);
  log_pipe_deinit(&sink1->super);
  log_pipe_unref(&sink1->super);
  log_pipe_unref(owner_pipe1);

  /* the "new" config's instance: same id, same key, in a block at the same
   * place -- must pick up where agg1 left off, both the accumulated value
   * and the timer, and replay there */
  FilterXExpr *agg2 = _new_aggregate_with_id("reloadkey", 1, 60, "myagg");

  LogPipeMock *sink2 = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink2->super));
  LogPipe *owner_pipe2 = _new_placed_pipe_of_block(filterx_compound_expr_new_va(FALSE, filterx_expr_ref(agg2), NULL),
                                                   "source(s)>log");
  log_pipe_append(owner_pipe2, &sink2->super);
  _evaluate_in_pipe(owner_pipe2);

  FilterXObject *result2 = filterx_expr_eval(agg2);
  cr_assert_not_null(result2);
  FilterXObject *values2 = _result_values(result2);
  /* 1 (from agg1) + 1 (this message) == 2: the running total survived */
  cr_assert_eq(_extract_int_field(values2, "count"), 2);
  filterx_object_unref(values2);
  filterx_object_unref(result2);

  /* the timer must have been re-armed too, not just the value carried
   * over -- otherwise this key would never time out again */
  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);
  FILTERX_STRING_DECLARE_ON_STACK(fx_key, "reloadkey", -1);
  cr_assert(filterx_function_aggregate_test_expire(agg2, "source(s)>log", fx_key));
  FILTERX_STRING_CLEAR_FROM_STACK(fx_key);
  filterx_eval_set_context(standing_context);

  cr_assert_eq(sink2->captured_messages->len, 1);

  filterx_expr_unref(agg2);
  _unplace_pipe(owner_pipe2);
  log_pipe_deinit(owner_pipe2);
  log_pipe_deinit(&sink2->super);
  log_pipe_unref(&sink2->super);
  log_pipe_unref(owner_pipe2);

  persist_config_free(configuration->persist);
  configuration->persist = NULL;
}

/* without "id", a (simulated) reload must NOT carry state over -- this is
 * the regression guard for the opt-in behavior. */
Test(func_aggregate, test_shared_state_does_not_survive_a_simulated_reload_without_id)
{
  cr_assert_null(configuration->persist);
  configuration->persist = persist_config_new();

  FilterXExpr *agg1 = _new_aggregate("reloadkey2", 1, 60);

  LogPipeMock *sink1 = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink1->super));
  LogPipe *owner_pipe1 = _new_owner_pipe();
  log_pipe_append(owner_pipe1, &sink1->super);

  _init_aggregate_as_sole_statement(agg1, owner_pipe1);

  FilterXObject *result1 = _eval_for_new_message(agg1, NULL);
  cr_assert_not_null(result1);
  filterx_object_unref(result1);

  filterx_expr_deinit(agg1, configuration);
  filterx_expr_unref(agg1);
  log_pipe_deinit(owner_pipe1);
  log_pipe_deinit(&sink1->super);
  log_pipe_unref(&sink1->super);
  log_pipe_unref(owner_pipe1);

  FilterXExpr *agg2 = _new_aggregate("reloadkey2", 1, 60);

  LogPipeMock *sink2 = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink2->super));
  LogPipe *owner_pipe2 = _new_owner_pipe();
  log_pipe_append(owner_pipe2, &sink2->super);

  _init_aggregate_as_sole_statement(agg2, owner_pipe2);

  FilterXObject *result2 = _eval_for_new_message(agg2, NULL);
  cr_assert_not_null(result2);
  FilterXObject *values2 = _result_values(result2);
  /* starts fresh at 1, NOT 2 -- no id means no carry-over */
  cr_assert_eq(_extract_int_field(values2, "count"), 1);
  filterx_object_unref(values2);
  filterx_object_unref(result2);

  filterx_expr_deinit(agg2, configuration);
  filterx_expr_unref(agg2);
  log_pipe_deinit(owner_pipe2);
  log_pipe_deinit(&sink2->super);
  log_pipe_unref(&sink2->super);
  log_pipe_unref(owner_pipe2);

  persist_config_free(configuration->persist);
  configuration->persist = NULL;
}

static void
_assert_count_at_place(FilterXExpr *agg, FilterXEvalCall *call, gint64 expected_count)
{
  filterx_eval_get_context()->call = call;
  FilterXObject *result = filterx_expr_eval(agg);
  filterx_eval_get_context()->call = NULL;

  cr_assert_not_null(result);
  FilterXObject *values = _result_values(result);
  cr_assert_eq(_extract_int_field(values, "count"), expected_count);
  filterx_object_unref(values);
  filterx_object_unref(result);
}

/* an aggregate() in a body is evaluated at several places: the same key is
 * a separate group at each of them */
Test(func_aggregate, test_groups_are_separate_at_each_place)
{
  /* without a continuation: no timer or snapshot is involved */
  FilterXExpr *agg = _new_aggregate("placekey", 1, 60);
  FilterXEvalContext *ctx = filterx_eval_get_context();
  ctx->suspendable_expr = agg;
  cr_assert(filterx_expr_init(agg, configuration));
  ctx->suspendable_expr = NULL;

  LogPipe *pipe1 = _new_owner_pipe();
  pipe1->expr_path = g_strdup("source(s1)>filterx");
  LogPipe *pipe2 = _new_owner_pipe();
  pipe2->expr_path = g_strdup("source(s2)>filterx");

  FilterXEvalCall first_call = { .body_name = "body", .index = 0 };
  FilterXEvalCall second_call = { .body_name = "body", .index = 1 };
  FilterXEvalCall nested_in_first = { .body_name = "nested", .index = 0, .outer = &first_call };
  FilterXEvalCall nested_in_second = { .body_name = "nested", .index = 0, .outer = &second_call };
  FilterXEvalCall *calls[] = { NULL, &first_call, &second_call, &nested_in_first, &nested_in_second };

  for (gint64 count = 1; count <= 2; count++)
    {
      for (gsize i = 0; i < G_N_ELEMENTS(calls); i++)
        {
          _evaluate_in_pipe(pipe1);
          _assert_count_at_place(agg, calls[i], count);
          _evaluate_in_pipe(pipe2);
          _assert_count_at_place(agg, calls[i], count);
        }
    }

  ctx->pipe = NULL;
  filterx_expr_deinit(agg, configuration);
  filterx_expr_unref(agg);
  log_pipe_deinit(pipe1);
  log_pipe_deinit(pipe2);
  log_pipe_unref(pipe1);
  log_pipe_unref(pipe2);
}

/* "average" is the only aggregator that allocates its own per-(entry,
 * field) aux state (see FieldAverageState in func-aggregate.c); make sure
 * deinit()'s draining path frees it along with everything else, instead of
 * only exercising the plain sum path like the test above. */
Test(func_aggregate, test_deinit_drains_pending_entries_with_average_aux_state_without_leaking)
{
  FilterXExpr *agg = _new_aggregate_with_average_field("averagekey", 1, 60);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  FilterXObject *result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  filterx_object_unref(result);

  result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  filterx_object_unref(result);

  filterx_expr_deinit(agg, configuration);

  cr_assert_eq(sink->captured_messages->len, 0);

  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
}

Test(func_aggregate, test_expiring_an_already_closed_entry_is_a_no_op)
{
  FilterXExpr *agg = _new_aggregate("mykey", 1, 60);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  FilterXObject *result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  filterx_object_unref(result);

  /* the timer fires on the main thread with no filterx context active;
   * temporarily clear the libtest world's standing context to mimic that */
  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);

  FILTERX_STRING_DECLARE_ON_STACK(fx_key, "mykey", -1);
  cr_assert(filterx_function_aggregate_test_expire(agg, "", fx_key));
  cr_assert_eq(sink->captured_messages->len, 1);

  /* the group is closed: expiring the same key again is a no-op, not a
   * second replay */
  cr_assert_not(filterx_function_aggregate_test_expire(agg, "", fx_key));
  cr_assert_eq(sink->captured_messages->len, 1);
  FILTERX_STRING_CLEAR_FROM_STACK(fx_key);

  filterx_eval_set_context(standing_context);

  filterx_expr_deinit(agg, configuration);
  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
}

/* a pipe that aggregates one more message for the same key while a timed
 * out window is being replayed through it, standing in for the worker
 * thread that keeps processing messages while the main thread replays */
typedef struct
{
  LogPipe super;
  FilterXExpr *agg;
  gboolean aggregated;
} ReplayReentrantPipe;

static void
_replay_reentrant_pipe_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  ReplayReentrantPipe *self = (ReplayReentrantPipe *) s;

  if (!self->aggregated)
    {
      self->aggregated = TRUE;

      FilterXObject *result = filterx_expr_eval(self->agg);
      cr_assert_not_null(result);
      _assert_result_status(result, "absorbed");
      filterx_object_unref(result);
    }

  log_pipe_forward_msg(s, msg, path_options);
}

static ReplayReentrantPipe *
_replay_reentrant_pipe_new(FilterXExpr *agg)
{
  ReplayReentrantPipe *self = g_new0(ReplayReentrantPipe, 1);

  log_pipe_init_instance(&self->super, configuration);
  self->super.queue = _replay_reentrant_pipe_queue;
  self->agg = agg;
  return self;
}

Test(func_aggregate, test_message_arriving_during_replay_opens_a_new_window)
{
  FilterXExpr *agg = _new_aggregate("replaykey", 1, 60);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  ReplayReentrantPipe *reentrant = _replay_reentrant_pipe_new(agg);
  cr_assert(log_pipe_init(&reentrant->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &reentrant->super);
  log_pipe_append(&reentrant->super, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  FilterXObject *result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  filterx_object_unref(result);

  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);

  FILTERX_STRING_DECLARE_ON_STACK(fx_key, "replaykey", -1);
  cr_assert(filterx_function_aggregate_test_expire(agg, "", fx_key));
  FILTERX_STRING_CLEAR_FROM_STACK(fx_key);

  filterx_eval_set_context(standing_context);

  cr_assert(reentrant->aggregated);
  cr_assert_eq(sink->captured_messages->len, 1);

  /* 2, not 1: the mid-replay message opened its own window, not the expiring one */
  result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  FilterXObject *values = _result_values(result);
  cr_assert_eq(_extract_int_field(values, "count"), 2);
  filterx_object_unref(values);
  filterx_object_unref(result);

  filterx_expr_deinit(agg, configuration);
  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&reentrant->super);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(&reentrant->super);
  log_pipe_unref(owner_pipe);
}

Test(func_aggregate, test_replay_does_not_reevaluate_arguments)
{
  gint values_eval_count = 0;
  FilterXExpr *agg = _new_aggregate_with_counting_values("countkey", 60, &values_eval_count);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  FilterXObject *result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  filterx_object_unref(result);
  cr_assert_eq(values_eval_count, 1);

  result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  filterx_object_unref(result);
  cr_assert_eq(values_eval_count, 2);

  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);

  FILTERX_STRING_DECLARE_ON_STACK(fx_key, "countkey", -1);
  cr_assert(filterx_function_aggregate_test_expire(agg, "", fx_key));
  FILTERX_STRING_CLEAR_FROM_STACK(fx_key);

  filterx_eval_set_context(standing_context);

  /* the whole point: replay hands back entry->values directly via the
   * resume value, without ever touching values_expr again */
  cr_assert_eq(values_eval_count, 2);
  cr_assert_eq(sink->captured_messages->len, 1);

  filterx_expr_deinit(agg, configuration);
  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
}

Test(func_aggregate, test_floating_variable_survives_timeout_replay)
{
  FilterXExpr *set_x = filterx_assign_new(filterx_floating_variable_expr_new("x"),
                                          filterx_literal_new(filterx_string_new("hello", -1)));
  FilterXExpr *agg = _new_aggregate("floatkey", 1, 60);
  FilterXExpr *set_msg = filterx_assign_new(filterx_msg_variable_expr_new("MSG"),
                                            filterx_floating_variable_expr_new("x"));
  FilterXExpr *compound = filterx_compound_expr_new_va(FALSE, set_x, agg, set_msg, NULL);

  FilterXScopeVariableLayout *layout = filterx_scope_variable_layout_new(compound);
  set_libtest_filterx_scope(filterx_scope_new(NULL, layout));

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_compound_as_top_level_block(compound, owner_pipe);

  /* live path: sets x, runs aggregate() (arming the timer), then reads x
   * back via $MSG -- this direction always worked, since all statements of
   * a live pass share the same scope/generation */
  FilterXObject *result = filterx_expr_eval(compound);
  cr_assert_not_null(result);
  filterx_object_unref(result);

  cr_assert_eq(sink->captured_messages->len, 0);

  /* timeout replay: resumes evaluation starting at the aggregate()
   * statement, using the snapshot taken before it -- "x = ..." (before the
   * snapshot point) never re-runs, so this only works if the floating
   * variable's binding from the live pass survived into the snapshot and
   * is still visible to "$MSG = x;" (after the snapshot point) */
  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);

  FILTERX_STRING_DECLARE_ON_STACK(fx_key, "floatkey", -1);
  cr_assert(filterx_function_aggregate_test_expire(agg, "", fx_key));
  FILTERX_STRING_CLEAR_FROM_STACK(fx_key);

  filterx_eval_set_context(standing_context);

  cr_assert_eq(sink->captured_messages->len, 1);
  LogMessage *forwarded = log_pipe_mock_get_message(sink, 0);
  gssize msg_len;
  const gchar *msg_value = log_msg_get_value(forwarded, LM_V_MESSAGE, &msg_len);
  cr_assert_eq(msg_len, 5);
  cr_assert_eq(memcmp(msg_value, "hello", 5), 0);

  filterx_expr_deinit(compound, configuration);
  filterx_expr_unref(compound);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
  /* the scope itself is torn down by the libtest world's own teardown(),
   * but it does not own layout, so it must be freed here */
  filterx_scope_variable_layout_free(layout);
}

Test(func_aggregate, test_close_on_first_message_returns_value_without_arming_timer)
{
  FilterXExpr *agg = _new_aggregate_with_close_literal("closekey1", 1, 60, TRUE);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  /* closing on the very first message for a new key must still hand back
   * the merged value normally (live path), not via replay */
  FilterXObject *result = filterx_expr_eval(agg);
  cr_assert_not_null(result);
  _assert_result_status(result, "closed");
  filterx_object_unref(result);

  cr_assert_eq(sink->captured_messages->len, 0);

  /* the group was never armed/was immediately closed: no pending entry left */
  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);

  FILTERX_STRING_DECLARE_ON_STACK(fx_key, "closekey1", -1);
  cr_assert_not(filterx_function_aggregate_test_expire(agg, "", fx_key));
  FILTERX_STRING_CLEAR_FROM_STACK(fx_key);

  filterx_eval_set_context(standing_context);

  filterx_expr_deinit(agg, configuration);
  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
}

/* a merge that fails partway leaves entry->values half-updated (fields
 * before the failing one are already in, the rest aren't), and the message
 * is dropped: the group must not live on in that state -- not to swallow a
 * later close=, not to be replayed on timeout -- so a failed merge closes
 * and discards it, and the next message for the key starts over. */
Test(func_aggregate, test_merge_failure_discards_the_whole_context)
{
  /* message #2 brings a null "count": sum(1, null) has no meaning, so the
   * merge fails */
  FilterXExpr *values_expr = _scripted_values_expr_new(_new_count_values_dict(filterx_integer_new(1)),
                                                       _new_count_values_dict(filterx_null_new()),
                                                       _new_count_values_dict(filterx_integer_new(1)),
                                                       NULL);
  FilterXExpr *agg = _new_aggregate_with_values_expr("failkey", 60, values_expr);

  LogPipeMock *sink = log_pipe_mock_new(configuration);
  cr_assert(log_pipe_init(&sink->super));
  LogPipe *owner_pipe = _new_owner_pipe();
  log_pipe_append(owner_pipe, &sink->super);

  _init_aggregate_as_sole_statement(agg, owner_pipe);

  /* message #1: opens the group, arms its timer */
  FilterXObject *result = _eval_for_new_message(agg, NULL);
  cr_assert_not_null(result);
  _assert_result_status(result, "absorbed");
  FilterXObject *values = _result_values(result);
  cr_assert_eq(_extract_int_field(values, "count"), 1);
  filterx_object_unref(values);
  filterx_object_unref(result);

  /* message #2: the merge fails, aggregate() errors out */
  gboolean error_reported = FALSE;
  result = _eval_for_new_message(agg, &error_reported);
  cr_assert_null(result);
  cr_assert(error_reported);

  /* ... and the group is gone with it: nothing left to expire, so no
   * timeout replay for the half-merged state either */
  FilterXEvalContext *standing_context = filterx_eval_get_context();
  filterx_eval_set_context(NULL);

  FILTERX_STRING_DECLARE_ON_STACK(fx_key, "failkey", -1);
  cr_assert_not(filterx_function_aggregate_test_expire(agg, "", fx_key));
  FILTERX_STRING_CLEAR_FROM_STACK(fx_key);
  cr_assert_eq(sink->captured_messages->len, 0);

  filterx_eval_set_context(standing_context);

  /* message #3: starts a fresh group, i.e. count is 1 again rather than
   * 1 (message #1) + 1 (message #3) = 2 */
  result = _eval_for_new_message(agg, NULL);
  cr_assert_not_null(result);
  _assert_result_status(result, "absorbed");
  values = _result_values(result);
  cr_assert_eq(_extract_int_field(values, "count"), 1);
  filterx_object_unref(values);
  filterx_object_unref(result);

  filterx_expr_deinit(agg, configuration);
  filterx_expr_unref(agg);
  log_pipe_deinit(owner_pipe);
  log_pipe_deinit(&sink->super);
  log_pipe_unref(&sink->super);
  log_pipe_unref(owner_pipe);
}

/* the "aggregators" argument is only resolved to actual function pointers
 * at init() time (after the enclosing block has been optimized, so a dict
 * literal has had a chance to fold into a real literal expr -- see
 * _resolve_field_aggregators()), so construction itself always succeeds;
 * these three cases can only be observed to fail once the expr is
 * optimized and inited, same as e.g. regexp_search()'s pattern argument. */
static void
_assert_aggregators_init_error(FilterXExpr *aggregators_arg_expr)
{
  GList *args = NULL;
  args = g_list_append(args, filterx_function_arg_new("key", filterx_literal_new(filterx_string_new("k", -1))));
  args = g_list_append(args, filterx_function_arg_new("values", filterx_literal_new(filterx_dict_new())));
  args = g_list_append(args, filterx_function_arg_new("timeout", filterx_literal_new(filterx_integer_new(60))));
  args = g_list_append(args, filterx_function_arg_new("aggregators", aggregators_arg_expr));

  GError *args_err = NULL;
  GError *err = NULL;
  FilterXExpr *agg = filterx_function_aggregate_new(filterx_function_args_new(args, &args_err), &err);
  cr_assert_null(args_err);
  cr_assert_null(err);
  cr_assert_not_null(agg);

  agg = filterx_expr_optimize(agg);
  cr_assert_not(filterx_expr_init(agg, configuration));

  filterx_expr_unref(agg);
}

Test(func_aggregate, test_aggregators_argument_rejects_unknown_function_name)
{
  _assert_aggregators_init_error(filterx_literal_new(_new_field_aggregators_dict("no-such-function", "replace")));
}

Test(func_aggregate, test_aggregators_argument_must_be_a_literal_dict)
{
  /* not a literal at all */
  _assert_aggregators_init_error(filterx_floating_variable_expr_new("x"));
}

Test(func_aggregate, test_aggregators_argument_must_be_a_dict)
{
  /* literal, but not a dict */
  _assert_aggregators_init_error(filterx_literal_new(filterx_string_new("sum", -1)));
}

Test(func_aggregate, test_expr_is_compound_predicate)
{
  FilterXExpr *compound = filterx_compound_expr_new(FALSE);
  cr_assert(filterx_expr_is_compound(compound));

  FilterXExpr *literal = filterx_literal_new(filterx_integer_new(1));
  cr_assert_not(filterx_expr_is_compound(literal));

  filterx_expr_unref(compound);
  filterx_expr_unref(literal);
}

/*
 * where aggregate(), or a call to a body with one, may be, see
 * filterx_eval_register_suspending_expr()
 */

#define AGG "aggregate(key=($k), values={\"cnt\": 1}, timeout=10)"

static FilterXExpr *
_parse_block(const gchar *code)
{
  FilterXExpr *block = NULL;
  CfgLexer *lexer = cfg_lexer_new_buffer(configuration, code, strlen(code));

  cr_assert(cfg_run_parser(configuration, lexer, &filterx_parser, (gpointer *) &block, NULL),
            "failed to parse: %s", code);
  return block;
}

static void
_define_body(const gchar *name, const gchar *code)
{
  GError *error = NULL;
  cr_assert(filterx_named_body_define(configuration, name, _parse_block(code), &error), "%s",
            error ? error->message : "");
}

static void
_assert_init(const gchar *code, gboolean expected)
{
  FilterXExpr *block = filterx_expr_optimize(_parse_block(code));
  gboolean success = filterx_expr_init(block, configuration);

  cr_assert_eq(success, expected, "%s should be %s", code, expected ? "allowed" : "rejected");
  if (success)
    filterx_expr_deinit(block, configuration);
  else
    cr_assert(strstr(filterx_eval_get_error(0), "may suspend the evaluation is not allowed here"),
              "%s: %s", code, filterx_eval_get_error(0));
  filterx_eval_clear_errors();
  filterx_expr_unref(block);
}

static void
_define_suspending_bodies(void)
{
  _define_body("direct", "{ (s, v) = " AGG "; }");
  _define_body("indirect", "{ direct(); }");
  _define_body("plain", "{ $x = 1; }");
}

Test(func_aggregate, test_suspending_exprs_are_allowed_where_nothing_is_evaluated_before_them)
{
  _define_suspending_bodies();

  const gchar *allowed[] =
  {
    "{ " AGG "; }",
    "{ x = " AGG "; }",
    "{ (s, v) = " AGG "; }",
    "{ declare x = " AGG "; }",
    "{ $x.y = " AGG "; }",
    "{ $x[\"y\"] = " AGG "; }",
    "{ if (" AGG ") { $x = 1; }; }",
    "{ if ($a) { x = " AGG "; } else { y = " AGG "; }; }",
    "{ if ($a) { $x = 1; } elif (" AGG ") { $x = 2; }; }",
    "{ if atomic { x = " AGG "; } else { $x = 1; }; }",
    "{ switch ($a) { case \"b\": x = " AGG "; break; }; }",
    "{ direct(); }",
    "{ indirect(); }",
    "{ x = direct(); }",
    "{ if (indirect()) { $x = 1; }; }",
    "{ x = $a and plain(); }",
  };
  for (gsize i = 0; i < G_N_ELEMENTS(allowed); i++)
    _assert_init(allowed[i], TRUE);
}

Test(func_aggregate, test_suspending_exprs_are_rejected_anywhere_else)
{
  _define_suspending_bodies();

  const gchar *rejected[] =
  {
    "{ $a and " AGG "; }",
    "{ " AGG " or $a; }",
    "{ not " AGG "; }",
    "{ x = " AGG " + 1; }",
    "{ x = " AGG "[0]; }",
    "{ x = {\"y\": " AGG "}; }",
    "{ x = string(" AGG "); }",
    "{ x += " AGG "; }",
    "{ x =?? " AGG "; }",
    "{ $x.y =?? " AGG "; }",
    "{ $x[\"y\"] =?? " AGG "; }",
    "{ $x[" AGG "] = 1; }",
    "{ if ($a and " AGG ") { $x = 1; }; }",
    "{ x = " AGG " ? 1 : 2; }",
    "{ x = $a ? " AGG " : 2; }",
    "{ switch (" AGG ") { case \"b\": $x = 1; break; }; }",
    "{ direct() and direct(); }",
    "{ $a and indirect(); }",
  };
  for (gsize i = 0; i < G_N_ELEMENTS(rejected); i++)
    _assert_init(rejected[i], FALSE);
}

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
  cfg_init(configuration);
  init_libtest_filterx();
}

static void
teardown(void)
{
  /* the named bodies hold objects frozen in the environment of the test context */
  cfg_free(configuration);
  deinit_libtest_filterx();
  scratch_buffers_explicit_gc();
  app_shutdown();
}

TestSuite(func_aggregate, .init = setup, .fini = teardown);
