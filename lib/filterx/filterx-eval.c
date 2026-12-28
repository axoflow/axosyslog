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
#include "filterx/filterx-eval.h"
#include "filterx/filterx-error.h"
#include "filterx/filterx-expr.h"
#include "filterx/filterx-config.h"
#include "filterx/expr-compound.h"
#include "filterx/filterx-stashed-object.h"
#include "filterx/filterx-ref.h"
#include "logpipe.h"
#include "scratch-buffers.h"
#include "tls-support.h"
#include "apphook.h"

#define FILTERX_EVAL_SNAPSHOT_INITIAL_AREA_SIZE 512

TLS_BLOCK_DEFINE(filterx_eval);

TLS_BLOCK_START
{
  FilterXAllocator eval_allocator;
  /* the weak refs and the kept environments of the root evaluations of
   * the thread: emptied, not freed, when one ends, see
   * _release_thread_array() */
  GPtrArray *eval_weak_refs;
  GPtrArray *eval_kept_envs;
}
TLS_BLOCK_END;

#define eval_context   __tls_deref_named(filterx_eval, context)
#define eval_allocator __tls_deref(eval_allocator)
#define eval_weak_refs __tls_deref(eval_weak_refs)
#define eval_kept_envs __tls_deref(eval_kept_envs)

/* a thread array that grew past this is freed rather than emptied, so one
 * large evaluation does not pin its memory to the thread */
#define FILTERX_EVAL_THREAD_ARRAY_MAX_KEPT 1024

#define FAILURE_INFO_PREALLOC_SIZE 16

FilterXEvalContext *
filterx_eval_get_context_func(void)
{
  return eval_context;
}

FilterXScope *
filterx_eval_get_scope(void)
{
  if (eval_context)
    return eval_context->scope;
  return NULL;
}

void
filterx_eval_set_context_func(FilterXEvalContext *context)
{
  eval_context = context;
}

static FilterXError *
_push_new_error(FilterXEvalContext *context)
{
  if (context->error_count == FILTERX_CONTEXT_ERROR_STACK_SIZE)
    {
      msg_warning_once("FilterX: Reached maximum error stack size. "
                       "Increase this number and recompile or contact the AxoSyslog authors",
                       evt_tag_int("max_error_stack_size", FILTERX_CONTEXT_ERROR_STACK_SIZE));
      return NULL;
    }

  FilterXError *error = &context->errors[context->error_count++];
  memset(error, 0, sizeof(*error));
  return error;
}

static void
_update_error_location_from_expr(FilterXError *error, FilterXExpr *expr)
{
  /* we are propagating expr to the error if:
   *
   *   1) the expr associated with the error is unset
   *   2) the expr associated with the error does not have a location
   *   3) the expr is a statement
   */
  if ((!error->expr || !error->expr->lloc || expr->statement) && expr->lloc)
    filterx_error_set_expr(error, expr);

}

const gchar *
filterx_eval_get_place(FilterXEvalContext *context)
{
  const gchar *expr_path = context->pipe && context->pipe->expr_path ? context->pipe->expr_path : "";

  if (!context->call)
    return expr_path;

  /* the innermost call first, a body name is an identifier: this is
   * unambiguous whatever the names in the expression path contain */
  GString *place = scratch_buffers_alloc();
  for (FilterXEvalCall *call = context->call; call; call = call->outer)
    g_string_append_printf(place, "%s()#%u<", call->body_name, call->index);
  g_string_append(place, expr_path);
  return place->str;
}

void
filterx_eval_update_error_location_from_expr(FilterXExpr *expr)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  if (context->error_count == 0)
    filterx_eval_push_error_info_printf("Expr returned failure without setting an error state",
                                        "expr type=%s name=%s", expr->type, expr->name ? : "(unset)");
  FilterXError *error = &context->errors[context->error_count - 1];
  _update_error_location_from_expr(error, expr);
}

void
filterx_eval_push_error(const gchar *message, FilterXObject *object)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXError *error = _push_new_error(context);
  if (!error)
    return;

  filterx_error_set_values(error, message, object);
}

void
filterx_eval_push_falsy_error(const gchar *message, FilterXObject *object)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXError *error = _push_new_error(context);
  if (!error)
    return;

  filterx_falsy_error_set_values(error, message, object);
}

void
filterx_eval_push_error_static_info(const gchar *message, const gchar *info)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXError *error = _push_new_error(context);
  if (!error)
    return;

  filterx_error_set_values(error, message, NULL);
  filterx_error_set_static_info(error, info);
}

void
filterx_eval_push_error_info_printf(const gchar *message, const gchar *fmt, ...)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXError *error = _push_new_error(context);
  if (!error)
    return;

  filterx_error_set_values(error, message, NULL);

  va_list args;
  va_start(args, fmt);
  filterx_error_set_vinfo(error, fmt, args);
  va_end(args);
}

static void
_clear_pushed_errors(FilterXEvalContext *context)
{
  for (gint i = 0; i < context->error_count; i++)
    {
      filterx_error_clear(&context->errors[i]);
    }

  context->error_count = 0;
}

static inline void
_clear_errors(FilterXEvalContext *context)
{
  if (G_LIKELY(context->error_count == 0))
    return;

  _clear_pushed_errors(context);
}

static inline void
_zero_context(FilterXEvalContext *context)
{
  memset(context, 0, G_STRUCT_OFFSET(FilterXEvalContext, errors));
}

void
filterx_eval_clear_errors(void)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  if (!context)
    return;

  _clear_errors(context);
}

const gchar *
filterx_eval_get_last_error(void)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  return filterx_eval_get_error(context->error_count - 1);
}

const gchar *
filterx_eval_get_error(gint index)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  g_assert(context);
  g_assert(context->error_count);
  g_assert(index < context->error_count);

  return filterx_error_format(&context->errors[index]);
}

gint
filterx_eval_get_error_count(void)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  return context ? context->error_count : 0;
}

EVTTAG *
filterx_eval_format_error_tag(gint index)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  g_assert(context);
  g_assert(context->error_count);
  g_assert(index < context->error_count);

  return filterx_error_format_tag(&context->errors[index]);
}

EVTTAG *
filterx_eval_format_error_location_tag(gint index)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  g_assert(context);
  g_assert(context->error_count);
  g_assert(index < context->error_count);

  return filterx_error_format_location_tag(&context->errors[index]);
}

void
filterx_eval_dump_errors(const gchar *message)
{
  if (debug_flag)
    {
      gint error_count = filterx_eval_get_error_count();
      gchar buf[FILTERX_EVAL_ERROR_IDX_FMT_SIZE];

      for (gint err_idx = 0; err_idx < error_count; err_idx++)
        {
          msg_debug(message,
                    filterx_eval_format_error_index_tag(err_idx, buf),
                    filterx_eval_format_error_location_tag(err_idx),
                    filterx_eval_format_error_tag(err_idx));
        }
    }

  filterx_eval_clear_errors();
}

static inline FilterXFailureInfo *
_new_failure_info_entry(FilterXEvalContext *context)
{
  GArray *finfo = context->failure_info;
  g_assert(finfo);

  g_array_set_size(finfo, finfo->len + 1);

  return &g_array_index(finfo, FilterXFailureInfo, finfo->len - 1);
}

static void
_fill_failure_info(FilterXEvalContext *context, FilterXExpr *block, FilterXObject *block_res)
{
  if (!context->failure_info)
    return;

  g_assert(context->error_count);

  FilterXError *error = &context->errors[context->error_count - 1];

  if (error->falsy && !context->failure_info_collect_falsy)
    return;

  FilterXFailureInfo *failure_info = _new_failure_info_entry(context);
  failure_info->meta = filterx_object_ref(context->current_frame_meta);

  if (!error->message && context->failure_info_collect_falsy)
    {
      filterx_falsy_error_set_values(&failure_info->errors[0], "Falsy expression", block_res);
      _update_error_location_from_expr(&failure_info->errors[0], block);
      failure_info->error_count = 1;
      return;
    }

  for (gint i = 0; i < context->error_count; i++)
    {
      filterx_error_copy(&context->errors[i], &failure_info->errors[i]);
      filterx_eval_retain_object(&failure_info->errors[i].object);
    }
  failure_info->error_count = context->error_count;
}

static void
_failure_info_clear_entry(FilterXFailureInfo *failure_info)
{
  for (gint i = 0; i < failure_info->error_count; i++)
    filterx_error_clear(&failure_info->errors[i]);
  filterx_object_unref(failure_info->meta);
}

static void
_clear_failure_info(GArray *failure_info)
{
  for (guint i = 0; i < failure_info->len; ++i)
    {
      FilterXFailureInfo *fi = &g_array_index(failure_info, FilterXFailureInfo, i);
      _failure_info_clear_entry(fi);
    }

  g_array_set_size(failure_info, 0);
}

/* turn the value of a block (@expr) into the result of an evaluation,
 * consumes @res */
static FilterXEvalResult
_finish_eval(FilterXEvalContext *context, FilterXExpr *expr, FilterXObject *res)
{
  FilterXEvalResult result = FXE_FAILURE;

  if (!res)
    {
      g_assert(context->error_count);
      /* Open coded as this function is context specific. */
      if (debug_flag)
        {
          gint error_count = context->error_count;
          gchar buf[FILTERX_EVAL_ERROR_IDX_FMT_SIZE];

          for (gint err_idx = 0; err_idx < error_count; err_idx++)
            {
              msg_debug("FILTERX ERROR",
                        filterx_eval_format_error_index_tag(err_idx, buf),
                        filterx_eval_format_error_location_tag(err_idx),
                        filterx_eval_format_error_tag(err_idx));
            }
        }

      goto exit;
    }

  if (G_UNLIKELY(context->eval_control_modifier == FXC_DROP))
    result = FXE_DROP;
  else if (filterx_object_truthy(res))
    result = FXE_SUCCESS;
  /* NOTE: we only store the results into the message if the entire evaluation was successful */

exit:
  if (result == FXE_FAILURE)
    _fill_failure_info(context, expr, res);

  _clear_errors(context);
  filterx_object_unref(res);
  filterx_scope_set_dirty(context->scope);
  return result;
}

FilterXEvalResult
filterx_eval_exec(FilterXEvalContext *context, FilterXExpr *expr, FilterXJITExecFunc jit_exec)
{
  FilterXObject *res = NULL;
  if (jit_exec)
    res = jit_exec(context);
  else
    res = filterx_expr_eval(expr);

  return _finish_eval(context, expr, res);
}

gboolean
filterx_eval_init_child_with_continuation(FilterXExpr *parent, FilterXExpr *child, GlobalConfig *cfg,
                                          FilterXEvalContinuation *continuation, gsize statement_index,
                                          FilterXEvalContinueFunc continue_after)
{
  FilterXEvalContext *compile_context = filterx_eval_get_context();

  /* no context, no continuation to track (e.g. a bare init in a test) */
  if (!compile_context)
    return filterx_expr_init(child, cfg);

  const FilterXEvalContinuation *outer_continuation = compile_context->continuation;
  FilterXExpr *outer_suspendable_expr = compile_context->suspendable_expr;
  FilterXExpr *outer_tail_expr = compile_context->tail_expr;

  /* the outer continuation goes on after its statement with the value of
   * @parent: that is only right if it is the value of the statement, e.g.
   * not for a ternary on the right hand side of an assignment, which would
   * be skipped */
  gboolean resumable = !outer_continuation || compile_context->tail_expr == parent;

  *continuation = (FilterXEvalContinuation)
  {
    .statement_expr = child,
    .parent = parent,
    .statement_index = statement_index,
    .continue_after = continue_after,
    .outer = outer_continuation,
  };
  compile_context->continuation = continuation;
  compile_context->suspendable_expr = resumable ? child : NULL;
  compile_context->tail_expr = resumable ? child : NULL;

  gboolean ok = filterx_expr_init(child, cfg);

  compile_context->continuation = outer_continuation;
  compile_context->suspendable_expr = outer_suspendable_expr;
  compile_context->tail_expr = outer_tail_expr;
  return ok;
}

gboolean
filterx_eval_init_first_child(FilterXExpr *parent, FilterXExpr *child, GlobalConfig *cfg)
{
  FilterXEvalContext *compile_context = filterx_eval_get_context();

  if (!compile_context || compile_context->suspendable_expr != parent)
    return filterx_expr_init(child, cfg);

  compile_context->suspendable_expr = child;
  gboolean ok = filterx_expr_init(child, cfg);
  compile_context->suspendable_expr = parent;
  return ok;
}

gboolean
filterx_eval_init_tail_child(FilterXExpr *parent, FilterXExpr *child, GlobalConfig *cfg)
{
  FilterXEvalContext *compile_context = filterx_eval_get_context();

  if (!compile_context || compile_context->tail_expr != parent)
    return filterx_expr_init(child, cfg);

  compile_context->tail_expr = child;
  gboolean ok = filterx_expr_init(child, cfg);
  compile_context->tail_expr = parent;
  return ok;
}

gboolean
filterx_eval_register_suspending_expr(FilterXExpr *self, FilterXExpr *cause)
{
  FilterXEvalContext *compile_context = filterx_eval_get_context();

  /* no continuation to resume at, @self can't suspend (e.g. a bare init in
   * a test), but the body it calls has its own */
  if (!compile_context || (!compile_context->continuation && self == cause))
    return TRUE;

  if (compile_context->suspendable_expr == self)
    {
      compile_context->suspending_expr = cause;
      return TRUE;
    }

  const gchar *rule = "it is only allowed as a statement, as the right hand side of an = assignment "
                      "or as the condition of an if";
  if (self == cause)
    filterx_eval_push_error_info_printf("Expression that may suspend the evaluation is not allowed here", "%s", rule);
  else
    filterx_eval_push_error_info_printf("Call to a FilterX body that may suspend the evaluation is not allowed here",
                                        "%s, because of %s in the body at %s", rule, filterx_expr_get_text(cause),
                                        filterx_expr_format_location(cause)->str);
  return FALSE;
}

/* continue each parent enclosing @frame after the child the inner one is
 * nested in, with @res, what @frame->parent evaluated to */
static FilterXObject *
_continue_enclosing_frames(FilterXEvalContext *context, const FilterXEvalContinuation *frame, FilterXObject *res)
{
  for (; frame->outer; frame = frame->outer)
    {
      /* the body of a switch is done: a break ends there, see expr-switch.c */
      if (context->eval_control_modifier == FXC_BREAK && filterx_expr_is_compound(frame->parent) &&
          filterx_compound_expr_is_break_target(frame->parent))
        context->eval_control_modifier = FXC_UNSET;

      /* called on an error too: a parent may have to clean up */
      res = frame->outer->continue_after(frame->outer, res);
    }
  return res;
}

/* re-enter the innermost parent, then continue each enclosing one after
 * the child the inner one is nested in */
static FilterXObject *
_resume_frames(FilterXEvalContext *context, const FilterXEvalContinuation *frame)
{
  if (!frame->parent)
    return filterx_expr_eval(frame->statement_expr);

  FilterXObject *res;
  if (filterx_expr_is_compound(frame->parent))
    res = filterx_compound_expr_eval_ext(frame->parent, frame->statement_index);
  else
    res = frame->continue_after(frame, filterx_expr_eval(frame->statement_expr));

  return _continue_enclosing_frames(context, frame, res);
}

/* the caller of a call that returned @result (consumed): the statement it
 * is in is evaluated again, with @result as the resume value the call takes
 * (see _eval_call() in filterx-named-body.c), the way an expression that
 * suspended the evaluation takes its own.  A failed call fails the
 * statement, and with it the parents it is in */
static FilterXObject *
_resume_after_call(FilterXEvalContext *context, const FilterXEvalContinuation *frame, FilterXObject *result)
{
  if (result)
    {
      context->resume_value = result;
      FilterXObject *res = _resume_frames(context, frame);
      filterx_object_unref(context->resume_value);
      context->resume_value = NULL;
      return res;
    }

  FilterXObject *res = NULL;
  if (frame->parent && !filterx_expr_is_compound(frame->parent))
    res = frame->continue_after(frame, NULL);
  return _continue_enclosing_frames(context, frame, res);
}

static void
_free_saved_call(FilterXEvalCall *call)
{
  g_free(call->body_name);
  g_free(call);
}

/* the body of the innermost call evaluated to @res: close the frame of the
 * call and continue in the caller, call by call */
static FilterXObject *
_resume_calls(FilterXEvalContext *context, FilterXObject *res, const FilterXEvalContinuation **block_continuation)
{
  while (context->call)
    {
      FilterXEvalCall *call = context->call;
      context->call = call->outer;

      /* opened before the snapshot was taken, which has no errors: all of
       * them were pushed in the frame */
      FilterXAtomicFrame frame = { .error_count = 0 };
      res = call->end(call->expr, context, &frame, res);

      /* see filterx_eval_register_suspending_expr() */
      g_assert(call->continuation);
      *block_continuation = call->continuation;
      res = _resume_after_call(context, call->continuation, res);

      _free_saved_call(call);
    }
  return res;
}

/* the block a continuation belongs to, the equivalent of the block passed
 * to filterx_eval_exec() */
static FilterXExpr *
_continuation_block(const FilterXEvalContinuation *frame)
{
  while (frame->outer)
    frame = frame->outer;
  return frame->parent ? frame->parent : frame->statement_expr;
}

/*
 * Resume evaluation in @context (the active one) at @continuation, with
 * @resume_value handed to whoever takes it (filterx_eval_take_resume_value()).
 * The result is the same as that of a filterx_eval_exec() of the whole
 * block would be.
 */
FilterXEvalResult
filterx_eval_resume_continuation(FilterXEvalContext *context, const FilterXEvalContinuation *continuation,
                                 FilterXObject *resume_value)
{
  g_assert(context == filterx_eval_get_context());

  context->eval_control_modifier = FXC_UNSET;
  context->resume_value = filterx_object_ref(resume_value);

  FilterXObject *res = _resume_frames(context, continuation);

  /* whoever the continuation resumed into was supposed to consume this via
   * filterx_eval_take_resume_value(); if it's still here, nothing did */
  filterx_object_unref(context->resume_value);
  context->resume_value = NULL;

  /* the block evaluated as a whole: that of the outermost caller */
  const FilterXEvalContinuation *block_continuation = continuation;
  res = _resume_calls(context, res, &block_continuation);

  return _finish_eval(context, _continuation_block(block_continuation), res);
}

static GPtrArray *
_thread_weak_refs(void)
{
  if (!eval_weak_refs)
    eval_weak_refs = g_ptr_array_new_full(32, (GDestroyNotify) filterx_object_unref);
  return eval_weak_refs;
}

static GPtrArray *
_thread_kept_envs(void)
{
  if (!eval_kept_envs)
    eval_kept_envs = g_ptr_array_new_with_free_func((GDestroyNotify) filterx_env_unref);
  return eval_kept_envs;
}

/* Releases what a root evaluation added to a thread array: it started at
 * @offset, which is 0 unless the root is nested into another one (the unit
 * tests keep one standing). */
static void
_release_thread_array(GPtrArray **thread_array, guint offset)
{
  GPtrArray *array = *thread_array;

  if (offset == 0 && array->len > FILTERX_EVAL_THREAD_ARRAY_MAX_KEPT)
    {
      *thread_array = NULL;
      g_ptr_array_free(array, TRUE);
    }
  else
    {
      g_ptr_array_set_size(array, offset);
    }
}

void
filterx_eval_begin_context(FilterXEvalContext *context,
                           FilterXEvalContext *previous_context,
                           FilterXScope *scope,
                           LogMessage *msg)
{
  filterx_scope_set_message(scope, msg);

  _zero_context(context);
  context->msg = msg;
  context->scope = scope;

  if (previous_context)
    {
      context->weak_refs = previous_context->weak_refs;
      context->kept_envs = previous_context->kept_envs;
      context->allocator = previous_context->allocator;
      if (filterx_scope_is_fork_point(previous_context->scope))
        {
          /* save allocator position when crossing fork points.
           * scopes are allowed to move variables from previous scopes until
           * they reach a fork point.
           */
          filterx_allocator_save_position(context->allocator, &context->allocator_position);
          context->allocator_position_saved = TRUE;
        }
      context->failure_info = previous_context->failure_info;
      context->failure_info_collect_falsy = previous_context->failure_info_collect_falsy;
      context->weak_refs_offset = context->weak_refs->len;
    }
  else
    {
      context->weak_refs = _thread_weak_refs();
      context->weak_refs_offset = context->weak_refs->len;
      context->kept_envs = _thread_kept_envs();
      context->kept_envs_offset = context->kept_envs->len;
      filterx_allocator_init(&eval_allocator);
      context->allocator = &eval_allocator;
    }
  context->previous_context = previous_context;

  context->eval_control_modifier = FXC_UNSET;
  context->allocations_shared = FALSE;
  filterx_eval_set_context(context);
}

void
filterx_eval_end_context(FilterXEvalContext *context)
{
  if (!context->previous_context)
    {
      _release_thread_array(&eval_weak_refs, context->weak_refs_offset);
      filterx_allocator_empty(&eval_allocator);
      if (context->failure_info)
        {
          _clear_failure_info(context->failure_info);
          g_array_free(context->failure_info, TRUE);
        }
    }
  else if (context->allocator_position_saved)
    {
      /* we can only drop our weakrefs/allocator if we are not reusing variables
       * from previous scopes (this is only allowed until a fork point is reached).
       *
       * NOTE: the fork may end while we are running (see
       * filterx_scope_unmark_fork_point()), our descendants may move
       * variables out of the previous scopes from then on.  The position saved in
       * filterx_eval_begin_context() is discarded then instead of being
       * restored: our allocations are released by the outermost context,
       * like those of a scope that did not start at a fork point.  It has
       * to be dropped all the same, as the positions are restored in order.
       */
      if (filterx_scope_is_fork_point(context->previous_context->scope))
        {
          g_ptr_array_set_size(context->weak_refs, context->weak_refs_offset);
          filterx_allocator_restore_position(context->allocator, &context->allocator_position);
        }
      else
        {
          filterx_allocator_discard_position(context->allocator, &context->allocator_position);
        }
    }

  context->failure_info = NULL;
  filterx_object_unref(context->current_frame_meta);
  _clear_errors(context);
  /* last, see filterx_eval_keep_env_alive() */
  if (!context->previous_context)
    _release_thread_array(&eval_kept_envs, context->kept_envs_offset);
  filterx_eval_set_context(context->previous_context);
}

/*
 * The first direct change of the message in an atomic frame: the message
 * stays with the parent scope as it is and the change goes to a clone, the
 * message of the frame scope, even if the message is writable, so the
 * frame can be discarded.
 *
 * The clone takes over the ack the path owes for the message when it is
 * acked (log_msg_clone_ack()), which happens on a discard too.  So the
 * message gets an ack of its own here, released when the frame closes:
 * by acking the clone on a discard, by acking the message on a commit.
 *
 * The reference of the path moves to the clone as well: the message is
 * kept alive by the parent scope meanwhile, and a discard takes a
 * reference of the path again.
 */
static void
_atomic_frame_clone_message(FilterXEvalContext *context)
{
  g_assert(context->path_options);

  LogMessage *msg = context->msg;
  g_assert(msg == context->scope->msg);

  log_msg_add_ack(msg, context->path_options);
  context->msg = log_msg_clone_cow(msg, context->path_options);
  log_msg_unref(msg);
  filterx_scope_set_message(context->scope, context->msg);
}

LogMessage *
filterx_eval_make_message_writable(FilterXEvalContext *context)
{
  if (G_UNLIKELY(filterx_scope_is_frame(context->scope) && !filterx_scope_has_message_of_its_own(context->scope)))
    _atomic_frame_clone_message(context);
  else if (log_msg_is_write_protected(context->msg))
    {
      g_assert(context->path_options);
      filterx_scope_set_message(context->scope, log_msg_make_writable(&context->msg, context->path_options));
    }
  return context->msg;
}

gsize
filterx_eval_get_atomic_frame_size(FilterXEvalContext *context, FilterXScopeVariableLayout *layout)
{
  return filterx_scope_get_frame_alloc_size(context->scope, layout);
}

void
filterx_eval_begin_atomic(FilterXEvalContext *context, FilterXAtomicFrame *frame, FilterXScopeVariableLayout *layout,
                          FilterXScope *scope_storage, gsize scope_storage_size)
{
  filterx_scope_begin_frame(scope_storage, scope_storage_size, context->scope, layout);
  frame->error_count = context->error_count;
  context->scope = scope_storage;
}

/* closes the innermost frame, returns its scope */
static FilterXScope *
_end_atomic(FilterXEvalContext *context)
{
  FilterXScope *frame_scope = context->scope;

  g_assert(filterx_scope_is_frame(frame_scope));
  context->scope = frame_scope->parent_scope;
  return frame_scope;
}

void
filterx_eval_commit_atomic(FilterXEvalContext *context, FilterXAtomicFrame *frame)
{
  FilterXScope *frame_scope = _end_atomic(context);
  FilterXScope *parent = context->scope;

  if (!filterx_scope_has_message_of_its_own(frame_scope))
    {
      filterx_scope_commit_frame(frame_scope);
      filterx_scope_free_closed_frame(frame_scope);
      return;
    }

  g_assert(context->msg == frame_scope->msg);

  /* the message the frame changed: if the parent is a frame that has not
   * changed it, the parent restores it when it is discarded, and releases
   * its ack when it is closed, so it stays as it is */
  LogMessage *original = log_msg_ref(parent->msg);
  gboolean parent_takes_over = filterx_scope_is_frame(parent) && !filterx_scope_has_message_of_its_own(parent);

  filterx_scope_commit_frame(frame_scope);
  filterx_scope_free_closed_frame(frame_scope);

  if (parent_takes_over)
    log_msg_unref(original);
  else
    log_msg_drop(original, context->path_options, AT_PROCESSED);
}

static void
_discard_errors_since(FilterXEvalContext *context, gint error_count)
{
  if (context->error_count <= error_count)
    return;

  if (debug_flag)
    {
      gchar buf[FILTERX_EVAL_ERROR_IDX_FMT_SIZE];

      for (gint err_idx = error_count; err_idx < context->error_count; err_idx++)
        {
          msg_debug("FILTERX ATOMIC ROLLBACK",
                    filterx_eval_format_error_index_tag(err_idx, buf),
                    filterx_eval_format_error_location_tag(err_idx),
                    filterx_eval_format_error_tag(err_idx));
        }
    }

  for (gint i = error_count; i < context->error_count; i++)
    filterx_error_clear(&context->errors[i]);
  context->error_count = error_count;
}

void
filterx_eval_discard_atomic(FilterXEvalContext *context, FilterXAtomicFrame *frame, gboolean drop_errors)
{
  FilterXScope *frame_scope = _end_atomic(context);

  if (filterx_scope_has_message_of_its_own(frame_scope))
    {
      g_assert(context->msg == frame_scope->msg);

      /* acking the clone acks the message it was made of, see
       * _atomic_frame_clone_message() */
      log_msg_drop(context->msg, context->path_options, AT_PROCESSED);
      context->msg = log_msg_ref(context->scope->msg);
    }

  filterx_scope_discard_frame(frame_scope);
  filterx_scope_free_closed_frame(frame_scope);
  if (drop_errors)
    _discard_errors_since(context, frame->error_count);
}

void
filterx_eval_begin_restricted_context(FilterXEvalContext *context, FilterXEnvironment *env)
{
  _zero_context(context);
  context->weak_refs = env->weak_refs;
  context->eval_control_modifier = FXC_UNSET;
  context->previous_context = filterx_eval_get_context();
  context->env = env;
  context->allocations_shared = TRUE;
  filterx_eval_set_context(context);
}

void
filterx_eval_end_restricted_context(FilterXEvalContext *context)
{
  _clear_errors(context);
  filterx_eval_set_context(context->previous_context);
}

/*
 * Keeps @env, and so whatever is frozen into it, alive for as long as the
 * current evaluation: the environment of the configuration, or of a
 * stashed object (filterx_stash_retrieve()).  The array is released after the
 * weak refs, the errors and the failure info: an xref around a frozen
 * object still touches the object on its way out.
 *
 * Takes a reference of its own, unless @env is the last one kept:
 * the common case of pinning the same stash again in a row costs no
 * atomics, and the array is not searched.  An environment kept twice is no
 * problem otherwise, it only costs a reference.
 *
 * The caller has to keep @env alive during the call.
 */
void
filterx_eval_keep_env_alive(FilterXEnvironment *env)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  /* not in a restricted context: it does not run code */
  g_assert(context && context->kept_envs);

  GPtrArray *kept_envs = context->kept_envs;
  if (kept_envs->len && g_ptr_array_index(kept_envs, kept_envs->len - 1) == env)
    return;
  g_ptr_array_add(kept_envs, filterx_env_ref(env));
}

void
filterx_eval_begin_compile(FilterXEvalContext *context, GlobalConfig *cfg)
{
  FilterXConfig *config = filterx_config_get(cfg);
  filterx_eval_begin_restricted_context(context, config->global_env);
}

void
filterx_eval_end_compile(FilterXEvalContext *context)
{
  filterx_eval_end_restricted_context(context);
}

FilterXEvalControl
filterx_eval_get_control_modifier(FilterXEvalContext *context)
{
  return context->eval_control_modifier;
}

void
filterx_eval_set_control_modifier(FilterXEvalContext *context, FilterXEvalControl modifier)
{
  context->eval_control_modifier = modifier;
}

/*
 * What a snapshot holds has to stay valid regardless of which thread ends
 * up using it, and a resumed evaluation writes through it.
 *
 * A preserved object is shared: a hibernated one lasts as long as the
 * process, a frozen one as long as the environments the snapshot keeps
 * alive, see _keep_envs_alive().  Anything else is copied, with whatever
 * allocator the snapshot context has in effect.
 */
static FilterXObject *
_snapshot_value(FilterXObject *value)
{
  if (!value)
    return NULL;

  if (filterx_object_is_preserved(value))
    return filterx_object_ref(value);

  /* an xref around a frozen value: the xref belongs to the live evaluation,
   * so the snapshot gets one of its own, the frozen value is shared */
  if (filterx_object_is_ref(value) && filterx_object_is_preserved(filterx_ref_unwrap_ro(value)))
    return _filterx_ref_new(filterx_object_ref(filterx_ref_unwrap_ro(value)));

  return filterx_object_dup(value);
}

/* Give the snapshot references of its own to the environments the
 * evaluation keeps alive, so the frozen objects it shares stay valid across
 * a config reload or a reload of a stashed file.  The snapshot has to be
 * the current context: the references go there. */
static void
_keep_envs_alive(FilterXEvalContext *new_context, FilterXEvalContext *context)
{
  g_assert(filterx_eval_get_context() == new_context);

  GPtrArray *kept_envs = context->kept_envs;
  for (guint i = 0; i < kept_envs->len; i++)
    filterx_eval_keep_env_alive(g_ptr_array_index(kept_envs, i));
}

FilterXEvalContext *
filterx_eval_context_dup(FilterXEvalContext *context, FilterXEnvironment *config_env)
{
  g_assert(context == filterx_eval_get_context());
  g_assert(config_env);

  /* A snapshot is a fork that runs later, so sync first, like
   * filterx_eval_begin_fork().  Not in an atomic frame, though: that would
   * commit the changes of the frame early, filterx_scope_dup() writes them
   * to the messages of the snapshot instead. */
  if (!filterx_scope_is_frame(context->scope))
    {
      g_assert(context->path_options || !log_msg_is_write_protected(context->msg));

      /* The dirty flag gates filterx_scope_sync(), but an assignment does not set
       * it: filterx_eval_exec() does, when a block returns.  A fork happens
       * between blocks, so the flag is already set there, while a snapshot is
       * taken in the middle of a block, whose changes are not flagged yet.
       * Forcing it costs a walk at most: the sync only writes the variables
       * that are assigned or hold a dirty value. */
      filterx_scope_set_dirty(context->scope);
      filterx_scope_sync(context->scope, &context->msg, context->path_options);
    }
  g_assert(context->scope->msg == context->msg);

  FilterXEvalContext *new_context = g_new0(FilterXEvalContext, 1);

  /* standalone context: not linked to where it was taken from */
  new_context->weak_refs = g_ptr_array_new_full(32, (GDestroyNotify) filterx_object_unref);
  new_context->kept_envs = g_ptr_array_new_with_free_func((GDestroyNotify) filterx_env_unref);
  new_context->previous_context = NULL;

  /* an arena of its own, it goes with the context; small to start with,
   * as every snapshot has one */
  new_context->private_allocator = g_new0(FilterXAllocator, 1);
  filterx_allocator_init_ext(new_context->private_allocator, FILTERX_ALLOCATOR_ID_PRIVATE,
                             FILTERX_EVAL_SNAPSHOT_INITIAL_AREA_SIZE);
  new_context->allocator = new_context->private_allocator;
  /* no env: the one of @context is borrowed, and it is only needed to
   * freeze objects, which a running evaluation does not do */
  new_context->eval_control_modifier = FXC_UNSET;
  new_context->allocations_shared = FALSE;
  new_context->pipe = log_pipe_ref(context->pipe);

  FilterXEvalCall **next_call = &new_context->call;
  for (FilterXEvalCall *call = context->call; call; call = call->outer)
    {
      FilterXEvalCall *new_call = g_new(FilterXEvalCall, 1);

      *new_call = *call;
      new_call->body_name = g_strdup(call->body_name);
      new_call->outer = NULL;
      *next_call = new_call;
      next_call = &new_call->outer;
    }

  /* the clones made below store their weak refs in the current context,
   * which has to be the new one */
  filterx_eval_set_context(new_context);

  /* the snapshot can outlive the configuration, see the header */
  filterx_eval_keep_env_alive(config_env);

  _keep_envs_alive(new_context, context);
  new_context->scope = filterx_scope_dup(context->scope, _snapshot_value);
  /* a reference of our own, like that of the path in a live evaluation:
   * the close of a resumed atomic frame and filterx_eval_make_message_writable()
   * move it to another message */
  new_context->msg = log_msg_ref(new_context->scope->msg);
  new_context->current_frame_meta = _snapshot_value(context->current_frame_meta);

  filterx_eval_set_context(context);

  return new_context;
}

void
filterx_eval_context_free_dup(FilterXEvalContext *context)
{
  if (!context)
    return;

  log_msg_unref(context->msg);
  filterx_scope_free(context->scope);
  log_pipe_unref(context->pipe);
  while (context->call)
    {
      FilterXEvalCall *call = context->call;

      context->call = call->outer;
      _free_saved_call(call);
    }

  filterx_object_unref(context->current_frame_meta);
  _clear_errors(context);
  if (context->failure_info)
    {
      _clear_failure_info(context->failure_info);
      g_array_free(context->failure_info, TRUE);
    }
  g_ptr_array_free(context->weak_refs, TRUE);
  /* after the weak refs and the errors, see filterx_eval_keep_env_alive() */
  g_ptr_array_free(context->kept_envs, TRUE);

  /* last: everything released above may still have touched objects living
   * in the arena (their free_fn, the parent_container links) */
  if (context->private_allocator)
    {
      filterx_allocator_clear(context->private_allocator);
      g_free(context->private_allocator);
    }
  g_free(context);
}

void
filterx_eval_freeze_object(FilterXObject **object)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  /* only compile contexts have an env, so this can only be called during
   * compile time. Without env, the object is silently never frozen (nor
   * tracked anywhere else), which just leaks it -- so this is a hard
   * requirement, not a soft/optional one. */
  g_assert(context && context->env);
  g_assert(!filterx_object_is_allocator_resident(*object));
  filterx_env_freeze_object(context->env, object);
}

void
filterx_eval_enable_failure_info(FilterXEvalContext *context, gboolean collect_falsy)
{
  if (context->failure_info)
    return;

  context->failure_info = g_array_sized_new(FALSE, TRUE, sizeof(FilterXFailureInfo), FAILURE_INFO_PREALLOC_SIZE);
  context->failure_info_collect_falsy = collect_falsy;

  while (context->previous_context)
    {
      context->previous_context->failure_info = context->failure_info;
      context->previous_context->failure_info_collect_falsy = context->failure_info_collect_falsy;

      context = context->previous_context;
    }
}

void
filterx_eval_clear_failure_info(FilterXEvalContext *context)
{
  if (context->failure_info)
    _clear_failure_info(context->failure_info);
}

GArray *
filterx_eval_get_failure_info(FilterXEvalContext *context)
{
  return context->failure_info;
}

EVTTAG *
filterx_eval_format_error_index_tag(gint index, gchar *buf)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  g_assert(context);

  g_snprintf(buf, FILTERX_EVAL_ERROR_IDX_FMT_SIZE, "[%d/%d]", index + 1, context->error_count);
  return evt_tag_str("err_idx", buf);
}

EVTTAG *
filterx_format_eval_result(FilterXEvalResult result)
{
  const gchar *eval_result = NULL;
  switch (result)
    {
    case FXE_SUCCESS:
      eval_result = "matched";
      break;
    case FXE_DROP:
      eval_result = "explicitly dropped";
      break;
    case FXE_FAILURE:
      eval_result = "unmatched";
      break;
    default:
      g_assert_not_reached();
      break;
    }
  return evt_tag_str("result", eval_result);
}

static void
_deinit_tls(gpointer user_data)
{
  g_clear_pointer(&eval_weak_refs, g_ptr_array_unref);
  g_clear_pointer(&eval_kept_envs, g_ptr_array_unref);
  filterx_allocator_clear(&eval_allocator);
}

void
filterx_eval_global_init(void)
{
  register_application_thread_deinit_hook(_deinit_tls, NULL);
}

void
filterx_eval_global_deinit(void)
{
  _deinit_tls(NULL);
}
