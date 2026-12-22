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
#ifndef FILTERX_EVAL_H_INCLUDED
#define FILTERX_EVAL_H_INCLUDED

#include "filterx/filterx-scope.h"
#include "filterx/filterx-expr.h"
#include "filterx/filterx-error.h"
#include "filterx/filterx-object.h"
#include "filterx/filterx-allocator.h"
#include "filterx/filterx-env.h"
#include "filterx/filterx-stashed-object.h"
#include "template/eval.h"
#include "tls-support.h"

#define FILTERX_CONTEXT_ERROR_STACK_SIZE (4)
#define FILTERX_EVAL_ERROR_IDX_FMT_SIZE (8)

typedef enum _FilterXEvalResult
{
  FXE_SUCCESS,
  FXE_FAILURE,
  FXE_DROP,
} FilterXEvalResult;


typedef enum _FilterXEvalControl
{
  /* default, not set value, not to be confused with the unset() function */
  FXC_UNSET,
  /* exit from the current filterx {} block with success (matched), drop the message */
  FXC_DROP,
  /* exit from the current filterx {} block with success (matched), accept the message */
  FXC_DONE,
  /* exit from the innermost enclosing switch, continue execution with the statement after it,
   * only valid inside a switch, enforced at init */
  FXC_BREAK,
} FilterXEvalControl;

typedef struct _FilterXFailureInfo
{
  FilterXObject *meta;
  FilterXError errors[FILTERX_CONTEXT_ERROR_STACK_SIZE];
  gint error_count;
} FilterXFailureInfo;

/*
 * An atomic frame runs a part of a block as a transaction: its changes
 * (variables and the message) are either committed together, or discarded,
 * see filterx_eval_begin_atomic().  The frame is a scope (see
 * filterx_scope_begin_frame()), this is what the evaluation keeps on top of
 * it while the frame is open.
 */
typedef struct _FilterXAtomicFrame FilterXAtomicFrame;
struct _FilterXAtomicFrame
{
  /* the errors pushed before the frame was opened */
  gint error_count;
};

/*
 * FilterXEvalContinuation: a point to resume evaluation at later, e.g.
 * once a function call within a statement (like aggregate()) decides that
 * a delayed continuation is needed.
 *
 * Each statement of a compound has one, owned by the compound: it lives as
 * long as the expression tree does, so a pointer to it can be kept.  So
 * does a child of an expression that has to do something once the child
 * is evaluated, e.g. the condition of a conditional, which picks the
 * branch to evaluate next (see filterx_eval_init_child_with_continuation()).
 * Other expressions are transparent: a continuation of theirs is that of
 * the statement they are in, whose result is the result of the compound
 * nested in them.
 *
 * Resuming re-enters a compound parent at statement_index, or evaluates
 * statement_expr and hands its result to continue_after() of the parent.
 * Then it continues each enclosing parent after the child holding the
 * inner one with continue_after(), following outer, until the top level
 * (outer == NULL) is done.
 *
 * Without a parent, statement_expr is evaluated on its own.
 */
typedef struct _FilterXEvalContinuation FilterXEvalContinuation;

/* continues @continuation->parent once its child @continuation->statement_expr
 * evaluated to @child_result (consumed, NULL on an error), returns what
 * the evaluation of the parent would have returned */
typedef FilterXObject *(*FilterXEvalContinueFunc)(const FilterXEvalContinuation *continuation,
                                                  FilterXObject *child_result);

struct _FilterXEvalContinuation
{
  FilterXExpr *statement_expr;
  FilterXExpr *parent;
  /* the index of statement_expr if parent is a compound */
  gsize statement_index;
  FilterXEvalContinueFunc continue_after;
  const FilterXEvalContinuation *outer;
};

typedef struct _FilterXEvalContext FilterXEvalContext;
typedef struct _FilterXEvalCall FilterXEvalCall;

/* closes the frame of the call @call_expr opened for the body, which
 * evaluated to @result (consumed, NULL on an error), and returns what the
 * call evaluates to */
typedef FilterXObject *(*FilterXEvalEndCallFunc)(FilterXExpr *call_expr, FilterXEvalContext *context,
                                                 FilterXAtomicFrame *frame, FilterXObject *result);

/*
 * FilterXEvalCall: a call to a named body (name()) being evaluated.  The
 * continuations of a body end at its top, as it is shared by its callers:
 * a resume in the body continues in the caller through the calls of the
 * snapshot, see filterx_eval_resume_continuation().
 */
struct _FilterXEvalCall
{
  /* borrowed, in a snapshot too: the reference of the snapshot to its pipe
   * keeps the block of the caller alive, and with it the calls in it and
   * the bodies they call */
  FilterXExpr *expr;
  /* the site of the call: the index-th call to the body body_name in the
   * block of the caller, see filterx_named_body_index_calls().  After a
   * reload expr is gone, this tells which call of the new configuration
   * takes its place.  body_name is owned in a snapshot, borrowed otherwise */
  gchar *body_name;
  guint index;
  /* where the caller continues with the result of the call, always set for
   * a body that may suspend, see filterx_eval_register_suspending_expr() */
  const FilterXEvalContinuation *continuation;
  FilterXEvalEndCallFunc end;
  FilterXEvalCall *outer;
};

struct _FilterXEvalContext
{
  LogMessage *msg;
  const LogPathOptions *path_options;
  FilterXScope *scope;
  gint error_count;
  FilterXObject *current_frame_meta;
  /* a root evaluation adds to the array of its thread, from
   * weak_refs_offset on, and releases that part when it ends */
  GPtrArray *weak_refs;
  /* the environments kept alive for this evaluation, see
   * filterx_eval_keep_env_alive(): a root evaluation adds to the array of
   * its thread from kept_envs_offset on, a snapshot has one of its own.
   * NULL in a restricted context, which only builds an environment and
   * never runs code that would keep one alive. */
  GPtrArray *kept_envs;
  gint kept_envs_offset;
  FilterXAllocator *allocator;
  /* an arena owned by this context (a snapshot, see
   * filterx_eval_context_dup()), released along with it */
  FilterXAllocator *private_allocator;
  FilterXAllocatorPosition allocator_position;
  FilterXEvalControl eval_control_modifier;
  FilterXEvalContext *previous_context;

  guint8 failure_info_collect_falsy:1, allocations_shared:1, allocator_position_saved:1;
  /* the innermost call being evaluated, see FilterXEvalCall: on the stack
   * of the evaluation in a live context, owned by a snapshot */
  FilterXEvalCall *call;
  GArray *failure_info;
  gint weak_refs_offset;
  FilterXEnvironment *env;
  /* NOTE: Only meaningful while this context is active during compilation */
  const FilterXEvalContinuation *continuation;
  /* also for compilation, borrowed, see
   * filterx_eval_register_suspending_expr(): the expression that may
   * suspend in the current statement, the one whose value is that of the
   * current statement, and the last one registered as suspending */
  FilterXExpr *suspendable_expr;
  FilterXExpr *tail_expr;
  FilterXExpr *suspending_expr;

  /* the filterx pipe evaluating this context: borrowed in a live context,
   * a reference in a snapshot (filterx_eval_context_dup()), so a resumed
   * evaluation forwards to the pipe the message actually went through.  In
   * a compile context, the pipe initializing the block (borrowed): with
   * clones sharing the block, the first one */
  LogPipe *pipe;

  /* NOTE: only meaningful while resuming a FilterXEvalContinuation */
  FilterXObject *resume_value;

  /* NOTE: this must be the last member: the functions beginning a context only
   * zero the members before it, a slot is initialized when an error is
   * pushed into it */
  FilterXError errors[FILTERX_CONTEXT_ERROR_STACK_SIZE];
};

TLS_BLOCK_START_NAMED(filterx_eval)
{
  FilterXEvalContext *context;
}
TLS_BLOCK_END_NAMED(filterx_eval);

/* the same as filterx_eval_get_context() and filterx_eval_set_context(), out of line */
FilterXEvalContext *filterx_eval_get_context_func(void);
void filterx_eval_set_context_func(FilterXEvalContext *context);

#ifdef SYSLOG_NG_FILTERX_JIT_BITCODE

/* the bitcode is inlined into JIT compiled code, which cannot access thread
 * local storage, so it calls out to these */
#define filterx_eval_get_context() filterx_eval_get_context_func()
#define filterx_eval_set_context(context) filterx_eval_set_context_func(context)

#else

static inline FilterXEvalContext *
filterx_eval_get_context(void)
{
  return __tls_deref_named(filterx_eval, context);
}

static inline void
filterx_eval_set_context(FilterXEvalContext *context)
{
  __tls_deref_named(filterx_eval, context) = context;
}

#endif

FilterXScope *filterx_eval_get_scope(void);

/* the continuation of the statement being initialized: valid as long as
 * the expression tree is, see FilterXEvalContinuation */
static inline const FilterXEvalContinuation *
filterx_eval_get_continuation(void)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  return context ? context->continuation : NULL;
}

/* inits @child of @parent with @continuation (owned by @parent, so it
 * lives as long as the expression tree) as the continuation of the
 * expressions in @child, see FilterXEvalContinuation */
gboolean filterx_eval_init_child_with_continuation(FilterXExpr *parent, FilterXExpr *child, GlobalConfig *cfg,
                                                   FilterXEvalContinuation *continuation, gsize statement_index,
                                                   FilterXEvalContinueFunc continue_after);

/*
 * A resume evaluates the statement of the suspended expression again, so
 * nothing in the statement may be evaluated before that expression: it
 * would be evaluated twice (or take the resume value, if it can suspend
 * too).  That is why an expression may only suspend as
 *   - a statement on its own,
 *   - the right hand side of an assignment, which is evaluated first, or
 *   - the condition of an if, which has a continuation of its own.
 *
 * An expression that may suspend calls this from its init, with @cause as
 * the expression that suspends: itself, or one in the body it calls.
 * Returns FALSE with an error pushed if it is at any other place.
 */
gboolean filterx_eval_register_suspending_expr(FilterXExpr *self, FilterXExpr *cause);

/* inits @child, which @parent evaluates before anything else: it may
 * suspend if @parent may */
gboolean filterx_eval_init_first_child(FilterXExpr *parent, FilterXExpr *child, GlobalConfig *cfg);

/* inits @child, whose value becomes that of @parent unchanged, with nothing
 * left to do in @parent: a statement in it can continue after @parent */
gboolean filterx_eval_init_tail_child(FilterXExpr *parent, FilterXExpr *child, GlobalConfig *cfg);

/* one-shot: clears resume_value as it returns it */
static inline FilterXObject *
filterx_eval_take_resume_value(void)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  if (!context || !context->resume_value)
    return NULL;

  FilterXObject *value = context->resume_value;
  context->resume_value = NULL;
  return value;
}

/*
 * The place @context is evaluated at: the expression path of its pipe, and
 * the sites of the calls that lead from the block of the pipe to the
 * current one.  An expression in a body (or in a block with clones) is
 * evaluated at several places, each has its own name, which stays the same
 * after a reload as long as the pipe and the calls are found there again
 * (see log_filterx_pipe_resume_and_forward()).
 *
 * The result is borrowed: valid during the evaluation of the current
 * message, and until the current call returns.
 */
const gchar *filterx_eval_get_place(FilterXEvalContext *context);

void filterx_eval_update_error_location_from_expr(FilterXExpr *expr);
void filterx_eval_push_error(const gchar *message, FilterXObject *object);
void filterx_eval_push_falsy_error(const gchar *message, FilterXObject *object);
void filterx_eval_push_error_static_info(const gchar *message, const gchar *info);
void filterx_eval_push_error_info_printf(const gchar *message, const gchar *fmt, ...) G_GNUC_PRINTF(2, 3);
void filterx_eval_keep_env_alive(FilterXEnvironment *env);
FilterXEvalResult filterx_eval_exec(FilterXEvalContext *context, FilterXExpr *expr, FilterXJITExecFunc jit_exec);
FilterXEvalResult filterx_eval_resume_continuation(FilterXEvalContext *context,
                                                   const FilterXEvalContinuation *continuation,
                                                   FilterXObject *resume_value);
const gchar *filterx_eval_get_last_error(void);
const gchar *filterx_eval_get_error(gint index);
gint filterx_eval_get_error_count(void);
EVTTAG *filterx_eval_format_error_tag(gint index);
EVTTAG *filterx_eval_format_error_location_tag(gint index);
void filterx_eval_clear_errors(void);
EVTTAG *filterx_eval_format_error_index_tag(gint index, gchar *buf);
EVTTAG *filterx_format_eval_result(FilterXEvalResult result);
void filterx_eval_dump_errors(const gchar *message);

void filterx_eval_begin_context(FilterXEvalContext *context, FilterXEvalContext *previous_context,
                                FilterXScope *scope_storage, LogMessage *msg);
void filterx_eval_end_context(FilterXEvalContext *context);
LogMessage *filterx_eval_make_message_writable(FilterXEvalContext *context);

/*
 * filterx_eval_begin_atomic():
 *
 * Opens an atomic frame on @context: from here on the evaluation runs in
 * @scope_storage, a scope of filterx_eval_get_atomic_frame_size() bytes
 * (usually on the stack) that the frame initializes.  The frame has to be
 * closed by filterx_eval_commit_atomic(), which makes its changes visible
 * as if they were made without a frame, or by filterx_eval_discard_atomic(),
 * which drops its changes, including those made to the message, and if
 * @drop_errors is set, the errors pushed since the frame was opened.
 * Frames nest.
 *
 * With a NULL @layout the frame evaluates a part of the current block,
 * otherwise another block (a named body) compiled with @layout, see
 * filterx_scope_begin_frame().
 */
gsize filterx_eval_get_atomic_frame_size(FilterXEvalContext *context, FilterXScopeVariableLayout *layout);
void filterx_eval_begin_atomic(FilterXEvalContext *context, FilterXAtomicFrame *frame,
                               FilterXScopeVariableLayout *layout,
                               FilterXScope *scope_storage, gsize scope_storage_size);
void filterx_eval_commit_atomic(FilterXEvalContext *context, FilterXAtomicFrame *frame);
void filterx_eval_discard_atomic(FilterXEvalContext *context, FilterXAtomicFrame *frame, gboolean drop_errors);
void filterx_eval_begin_restricted_context(FilterXEvalContext *context, FilterXEnvironment *env);
void filterx_eval_end_restricted_context(FilterXEvalContext *context);

void filterx_eval_begin_compile(FilterXEvalContext *context, GlobalConfig *cfg);
void filterx_eval_end_compile(FilterXEvalContext *context);
void filterx_eval_freeze_object(FilterXObject **object);

/*
 * filterx_eval_context_dup():
 *
 * Takes a full, self contained snapshot of @context: its scope (and the
 * scope's entire parent chain) with all of its variables/values, and
 * current_frame_meta.  Every value is copied into the snapshot, except a
 * preserved one, which is shared: a hibernated one lasts as long as the
 * process, a frozen one as long as the environments the snapshot keeps
 * alive.  The atomic frames open in @context are kept apart, see
 * filterx_scope_dup().
 *
 * The result is a heap allocated, standalone FilterXEvalContext with no
 * previous_context and an arena of its own.  So it can be kept around
 * and used to resume evaluation later, potentially on a different
 * thread, long after @context (and the thread specific allocator/stack
 * storage it may be using) has gone away.
 *
 * @context must be the context that is currently active in this thread
 * (i.e.  filterx_eval_get_context() == context): it is set back as the
 * active context on return.
 *
 * @config_env is the environment of the configuration @context runs under
 * (FilterXConfig.global_env), which holds its frozen literals: the
 * snapshot keeps it alive, as it can outlive the configuration.  The
 * caller keeps the pointer, e.g.  from the init of the FilterX function
 * taking the snapshot.  It is mandatory.
 *
 * The returned context must eventually be released with
 * filterx_eval_context_free_dup().
 */
FilterXEvalContext *filterx_eval_context_dup(FilterXEvalContext *context, FilterXEnvironment *config_env);
void filterx_eval_context_free_dup(FilterXEvalContext *context);

FilterXEvalControl filterx_eval_get_control_modifier(FilterXEvalContext *context);
void filterx_eval_set_control_modifier(FilterXEvalContext *context, FilterXEvalControl modifier);

void filterx_eval_enable_failure_info(FilterXEvalContext *context, gboolean collect_falsy);
void filterx_eval_clear_failure_info(FilterXEvalContext *context);
GArray *filterx_eval_get_failure_info(FilterXEvalContext *context);

static inline void
filterx_eval_set_current_frame_meta(FilterXEvalContext *context, FilterXObject *meta)
{
  filterx_object_unref(context->current_frame_meta);
  context->current_frame_meta = filterx_object_ref(meta);
}

static inline void
filterx_eval_sync_message(FilterXEvalContext *context, LogMessage **pmsg, const LogPathOptions *path_options)
{
  if (!context)
    return;

  if (!filterx_scope_is_dirty(context->scope))
    return;

  filterx_scope_sync(context->scope, pmsg, path_options);
}

/*
 * The filterx state forks where a message is delivered to multiple
 * branches (see log_multiplexer_queue()): every branch has to start from
 * the same state, so the branches copy the variables of the forked scope
 * instead of moving them.
 *
 * The fork ends once no branch needs the state of the fork any more: when
 * all branches were run, or when a final branch reaches the end of its
 * junction, as no other branch is tried after that (see
 * log_path_options_pop_conditional()).  The rest of the path may move
 * variables again.  Ending a fork is idempotent, so both may happen.
 */
typedef struct _FilterXFork
{
  FilterXScope *scope;
} FilterXFork;

static inline void
filterx_eval_begin_fork(FilterXFork *fork, FilterXEvalContext *context, LogMessage **pmsg,
                        const LogPathOptions *path_options)
{
  filterx_eval_sync_message(context, pmsg, path_options);
  fork->scope = context ? context->scope : NULL;
  if (fork->scope)
    filterx_scope_mark_fork_point(fork->scope);
}

static inline void
filterx_eval_end_fork(FilterXFork *fork)
{
  if (!fork->scope)
    return;

  filterx_scope_unmark_fork_point(fork->scope);
  fork->scope = NULL;
}

/*
 * This is not a real weakref implementation as we will never get rid off
 * weak references until the very end of a scope.  If this wasn't the case
 * we would have to:
 *    1) run a proper GC
 *    2) notify weak references once the object is detroyed
 *
 * None of that exists now and I doubt ever will (but never say never).
 * Right now a weak ref is destroyed as a part of the scope finalization
 * process at which point circular references will be broken so the rest can
 * go too.
 */
static inline void
filterx_eval_store_weak_ref(FilterXObject *object)
{
  /* Preserved objects do not need weak refs. */
  if (object && (filterx_object_is_preserved(object)))
    return;

  if (object && !object->weak_referenced)
    {
      FilterXEvalContext *context = filterx_eval_get_context();
      /* avoid putting object to the list multiple times */
      object->weak_referenced = TRUE;
      g_assert(context->weak_refs);
      g_ptr_array_add(context->weak_refs, filterx_object_ref(object));
    }
}

#define FILTERX_EVAL_BEGIN_CONTEXT(eval_context, previous_context, msg, scope_var_layout) \
  do { \
    FilterXEvalContext *_prev_ctx = (FilterXEvalContext *)(previous_context); \
    FilterXScope *fx_scope = NULL; \
    gboolean local_scope = FALSE; \
    \
    if (!fx_scope) \
      { \
        gsize alloc_size = filterx_scope_get_alloc_size(scope_var_layout); \
        fx_scope = (FilterXScope *) g_alloca(alloc_size); \
        filterx_scope_init_instance(fx_scope, alloc_size, _prev_ctx ? _prev_ctx->scope : NULL, scope_var_layout); \
        local_scope = TRUE; \
      } \
    filterx_eval_begin_context(&eval_context, _prev_ctx, fx_scope, msg); \
    do


#define FILTERX_EVAL_END_CONTEXT(eval_context) \
    while(0); \
    \
    if (local_scope) \
      filterx_scope_clear(fx_scope); \
    filterx_eval_end_context(&eval_context); \
  } while(0)

static inline gboolean
filterx_eval_context_allocations_are_shared(FilterXEvalContext *context)
{
  if (!context)
    return FALSE;
  return context->allocations_shared;
}

static inline FilterXObject *
filterx_eval_malloc_object(gsize object_size, gsize alloc_size)
{
  FilterXEvalContext *context = filterx_eval_get_context();
  FilterXObject *result;

  if (!context || !context->allocator || !filterx_allocator_alloc_size_supported(context->allocator, alloc_size))
    {
      result = (FilterXObject *) g_malloc(alloc_size);
      memset(result, 0, object_size);
    }
  else
    {
      result = (FilterXObject *) filterx_allocator_malloc(context->allocator, alloc_size, object_size);
      result->allocator_id = context->allocator->id;
    }
  result->early_allocation = filterx_eval_context_allocations_are_shared(context);

  return result;
}

/* what filterx_eval_switch_allocator() saves: opaque, only good for
 * filterx_eval_restore_allocator() */
typedef gpointer FilterXAllocatorState;

static inline void
filterx_eval_switch_allocator(FilterXAllocator *new_allocator, FilterXAllocatorState *saved_state)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  /* no context, no allocator: nothing to switch away from */
  if (!context)
    {
      *saved_state = NULL;
      return;
    }
  *saved_state = context->allocator;
  context->allocator = new_allocator;
}

/* the id an object of @alloc_size allocated right now would carry:
 * FILTERX_ALLOCATOR_ID_HEAP if there is no allocator to allocate from, or if
 * the allocation is too large for it, see filterx_eval_malloc_object() */
static inline guint16
filterx_eval_current_allocator_id(gsize alloc_size)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  if (!context || !context->allocator || !filterx_allocator_alloc_size_supported(context->allocator, alloc_size))
    return FILTERX_ALLOCATOR_ID_HEAP;
  return context->allocator->id;
}

static inline void
filterx_eval_disable_allocator(FilterXAllocatorState *saved_state)
{
  filterx_eval_switch_allocator(NULL, saved_state);
}

static inline void
filterx_eval_restore_allocator(FilterXAllocatorState *saved_state)
{
  FilterXEvalContext *context = filterx_eval_get_context();

  if (context)
    context->allocator = (FilterXAllocator *) *saved_state;
  *saved_state = NULL;
}

/* unplug this object from the current context, and guarantee it remains
 * available past the end of the scope, at least until the returned
 * reference is dropped using filterx_object_unref().  A copy is made on
 * the heap, whatever allocator is in effect: it has to outlive the arenas. */
static inline FilterXObject *
filterx_eval_retain_dup(FilterXObject *object)
{
  if (!object || filterx_object_is_preserved(object))
    return filterx_object_ref(object);

  if (filterx_object_is_allocator_resident(object))
    {
      FilterXAllocatorState allocator_state;

      filterx_eval_disable_allocator(&allocator_state);
      FilterXObject *copy = filterx_object_dup(object);
      filterx_eval_restore_allocator(&allocator_state);
      return copy;
    }

#if SYSLOG_NG_ENABLE_DEBUG

  /* filterx_object_ref() clones a stack object: a caller handing one here
   * skipped the reference it owes */
  g_assert(("retaining a stack allocated object; take a reference first" &&
            !filterx_object_is_stack_allocated(object)));
#endif

  return filterx_object_ref(object);
}

static inline void
filterx_eval_retain_object(FilterXObject **pobject)
{
  FilterXObject *object = *pobject;

  *pobject = filterx_eval_retain_dup(object);
  filterx_object_unref(object);
}

void filterx_eval_global_init(void);
void filterx_eval_global_deinit(void);

#endif
