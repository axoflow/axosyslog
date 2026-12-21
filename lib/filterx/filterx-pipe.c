/*
 * Copyright (c) 2023 Balázs Scheidler <balazs.scheidler@axoflow.com>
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

#include "filterx/filterx-pipe.h"
#include "filterx/filterx-eval.h"
#include "filterx/filterx-config.h"
#include "filterx/filterx-type-inference.h"
#include "filterx/filterx-scope-var-layout.h"
#include "filterx/filterx-named-body.h"
#include "filterx/jit/jit.h"
#include "filterx/expr-atomic.h"
#include "stats/stats-registry.h"
#include "filterx/filterx-scope-stats.h"
#include "cfg.h"

typedef struct _LogFilterXPipe
{
  LogPipe super;
  gchar *name;
  /* a reference to a named body (filterx("name");): the block and the
   * layout are those of @body, borrowed while it is initialized */
  gchar *body_name;
  FilterXNamedBody *body;
  FilterXExpr *block;
  FilterXScopeVariableLayout *scope_var_layout;
  FilterXJITExecFunc jit_exec;
} LogFilterXPipe;

static void log_filterx_pipe_free(LogPipe *s);

/* the block @continuation belongs to: the parent of its outermost entry,
 * or its statement if it has none (see FilterXEvalContinuation) */
static FilterXExpr *
_get_block_of_continuation(const FilterXEvalContinuation *continuation)
{
  while (continuation->outer)
    continuation = continuation->outer;
  return continuation->parent ? : continuation->statement_expr;
}

/* the filterx pipe of @cfg at the place of @old_pipe in the configuration
 * (the same expression path, see log_pipe_get_clone_path()), NULL if there
 * is none */
static LogFilterXPipe *
_find_pipe_at_the_place_of(GlobalConfig *cfg, LogPipe *old_pipe)
{
  if (!old_pipe->expr_path)
    return NULL;

  GPtrArray *pipes = cfg->tree.initialized_pipes;
  for (guint i = 0; i < pipes->len; i++)
    {
      LogPipe *pipe = g_ptr_array_index(pipes, i);

      if (pipe->free_fn == log_filterx_pipe_free && g_strcmp0(pipe->expr_path, old_pipe->expr_path) == 0)
        return (LogFilterXPipe *) pipe;
    }
  return NULL;
}

/* the frames open at @continuation in its block: those of the atomic
 * blocks it is in, which close them as they are continued */
static guint
_count_frames_of_continuation(const FilterXEvalContinuation *continuation)
{
  guint num_frames = 0;

  for (; continuation; continuation = continuation->outer)
    {
      if (continuation->parent && filterx_expr_is_atomic(continuation->parent))
        num_frames++;
    }
  return num_frames;
}

static void
_append_level(GArray *levels, FilterXScopeVariableLayout *layout, const FilterXEvalContinuation *continuation)
{
  FilterXScopeResumeLevel level =
  {
    .layout = layout,
    .num_frames = _count_frames_of_continuation(continuation),
  };
  g_array_append_val(levels, level);
}

/* the calls of the new configuration at the sites of the ones in @calls
 * (the outermost first), starting from the block of @self: stored in
 * @new_calls, with the blocks they lead through in @levels.  FALSE if there
 * is no such call, or they don't lead to the block of @continuation. */
static gboolean
_find_calls_at_the_place_of(LogFilterXPipe *self, GPtrArray *calls, const FilterXEvalContinuation *continuation,
                            GPtrArray *new_calls, GArray *levels)
{
  FilterXExpr *block = self->block;
  FilterXScopeVariableLayout *layout = self->scope_var_layout;

  for (guint i = 0; i < calls->len; i++)
    {
      FilterXEvalCall *call = g_ptr_array_index(calls, i);
      FilterXExpr *new_call = filterx_named_body_find_call(block, call->body_name, call->index);

      if (!new_call || !filterx_named_body_call_get_continuation(new_call))
        return FALSE;
      g_ptr_array_add(new_calls, new_call);
      _append_level(levels, layout, filterx_named_body_call_get_continuation(new_call));

      FilterXNamedBody *body = filterx_named_body_call_get_body(new_call);
      block = filterx_named_body_get_block(body);
      layout = filterx_named_body_get_layout(body);
    }
  _append_level(levels, layout, continuation);
  return block == _get_block_of_continuation(continuation);
}

/* @saved_context was taken in an earlier configuration, @self is the
 * filterx pipe of the running one at the same place, which @continuation
 * belongs to: the variables of the snapshot are laid out for the old
 * compilation of the blocks, its calls are those of the old configuration,
 * and the old pipe leads into it, too.  Returns FALSE and leaves
 * @saved_context alone if @self does not lead to @continuation the same way
 * (through the same calls, with the same frames open). */
static gboolean
_move_snapshot_to_pipe(FilterXEvalContext *saved_context, LogFilterXPipe *self,
                       const FilterXEvalContinuation *continuation)
{
  GPtrArray *calls = g_ptr_array_new();
  GPtrArray *new_calls = g_ptr_array_new();
  GArray *levels = g_array_new(FALSE, FALSE, sizeof(FilterXScopeResumeLevel));
  FilterXScope *scope = NULL;

  for (FilterXEvalCall *call = saved_context->call; call; call = call->outer)
    g_ptr_array_insert(calls, 0, call);

  if (_find_calls_at_the_place_of(self, calls, continuation, new_calls, levels))
    scope = filterx_scope_new_resumed(saved_context->scope, (FilterXScopeResumeLevel *) levels->data, levels->len);

  if (scope)
    {
      g_assert(scope->msg == saved_context->msg);
      saved_context->scope = scope;

      for (guint i = 0; i < calls->len; i++)
        {
          FilterXEvalCall *call = g_ptr_array_index(calls, i);

          call->expr = g_ptr_array_index(new_calls, i);
          call->continuation = filterx_named_body_call_get_continuation(call->expr);
        }

      log_pipe_unref(saved_context->pipe);
      saved_context->pipe = log_pipe_ref(&self->super);
    }

  g_array_free(levels, TRUE);
  g_ptr_array_free(new_calls, TRUE);
  g_ptr_array_free(calls, TRUE);
  return scope != NULL;
}

/*
 * Resume @continuation in @saved_context (a snapshot taken with
 * filterx_eval_context_dup()) and pass the message on the way
 * log_filterx_pipe_queue() would have: forwarded by the pipe it went
 * through if the block succeeds, dropped (and marked unmatched on failure)
 * otherwise.
 *
 * @cfg is the configuration @continuation belongs to, the running one.
 * When the configuration the snapshot was taken in has been replaced since,
 * the message has not gone through any pipe of the running one: the block
 * resumes in the filterx pipe of @cfg at the place of the old pipe, through
 * the calls at the sites of the old ones, under the new variable layouts.
 * If @cfg has no such pipe, or that does not lead to @continuation through
 * the same calls and atomic blocks, there is nothing to resume, the message
 * is dropped with a warning.  Returns whether it was resumed.
 */
gboolean
log_filterx_pipe_resume_and_forward(FilterXEvalContext *saved_context, GlobalConfig *cfg,
                                    const FilterXEvalContinuation *continuation, FilterXObject *resume_value)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;

  /* the pipe of a configuration that is gone was deinitialized with it (a
   * GlobalConfig pointer could not tell: a later one may be allocated at the
   * same address), unlike the one of a configuration restored after a failed
   * reload */
  g_assert(saved_context->pipe);
  if (!(saved_context->pipe->flags & PIF_INITIALIZED))
    {
      LogFilterXPipe *pipe = cfg ? _find_pipe_at_the_place_of(cfg, saved_context->pipe) : NULL;
      if (!pipe || !_move_snapshot_to_pipe(saved_context, pipe, continuation))
        {
          msg_warning("FilterX block to resume is not in the configuration anymore, dropping the message",
                      evt_tag_str("expr_path", saved_context->pipe->expr_path),
                      evt_tag_msg_reference(saved_context->msg));
          return FALSE;
        }
    }

  LogFilterXPipe *self = (LogFilterXPipe *) saved_context->pipe;
  /* we must not already be in the middle of some other filterx evaluation
   * when a continuation gets resumed, this is assumed to be called from an
   * async event, like a timer */
  g_assert(filterx_eval_get_context() == NULL);
  filterx_eval_set_context(saved_context);
  /* a resumed block may write the message, which needs path_options to
   * clone a write protected one */
  saved_context->path_options = &path_options;

  msg_trace(">>>>>> filterx rule evaluation resumed",
            evt_tag_str("rule", self->name),
            log_pipe_location_tag(&self->super),
            evt_tag_msg_reference(saved_context->msg));

  FilterXEvalResult eval_res = filterx_eval_resume_continuation(saved_context, continuation, resume_value);

  msg_trace("<<<<<< filterx rule evaluation result",
            filterx_format_eval_result(eval_res),
            evt_tag_str("rule", self->name),
            log_pipe_location_tag(&self->super),
            evt_tag_int("dirty", filterx_scope_is_dirty(saved_context->scope)),
            evt_tag_msg_reference(saved_context->msg));

  LogMessage *msg = log_msg_ref(saved_context->msg);
  switch (eval_res)
    {
    case FXE_SUCCESS:
    {
      /* the snapshot is shared by whatever follows: sync it to the message
       * now, and keep the evaluations downstream from moving its variables
       * or leaving their allocations in its arena */
      FilterXFork fork;
      filterx_eval_begin_fork(&fork, saved_context, &msg, &path_options);
      path_options.filterx_context = saved_context;
      log_pipe_forward_msg(&self->super, msg, &path_options);
      filterx_eval_end_fork(&fork);
      break;
    }

    case FXE_FAILURE:
      log_path_options_mark_unmatched(&path_options);
    /* FALLTHROUGH */
    case FXE_DROP:
      log_msg_drop(msg, &path_options, AT_PROCESSED);
      break;

    default:
      g_assert_not_reached();
      break;
    }

  saved_context->path_options = NULL;
  filterx_eval_set_context(NULL);
  return TRUE;
}

static inline const gchar *
_jit_block_name(LogFilterXPipe *self, gchar *block_name_buf, gsize block_name_buf_size)
{
  g_snprintf(block_name_buf, block_name_buf_size, "block_%s", self->name);
  return block_name_buf;
}

static void
_compile_block(LogFilterXPipe *self, GlobalConfig *cfg)
{
  FilterXJIT *jit = filterx_config_get(cfg)->jit;

  if (!jit)
    return;

  if (!filterx_expr_can_compile(self->block))
    return;

  msg_debug("Compiling FilterX block", evt_tag_str("block", self->name), log_pipe_location_tag(&self->super));

  gchar block_name[1024];
  filterx_jit_ir_add_new_block(jit, _jit_block_name(self, block_name, G_N_ELEMENTS(block_name)),
                               self->scope_var_layout);
  FilterXIRValue result = filterx_expr_compile(self->block, jit);
  filterx_jit_ir_finish_current_block(jit, result);
}

static void
_infer_block_types(LogFilterXPipe *self)
{
#if SYSLOG_NG_ENABLE_JIT
  FilterXTypeEnv *env = filterx_type_env_new();
  filterx_expr_infer_types(self->block, env);
  filterx_type_env_trace_dump(env, "end of block");
  filterx_type_env_free(env);
#endif
}

static gboolean
_initialize_block(LogFilterXPipe *self, FilterXEvalContext *compile_context)
{
  GlobalConfig *cfg = log_pipe_get_config(&self->super);
  self->block = filterx_expr_optimize(self->block);

  if (!filterx_expr_init(self->block, cfg))
    return FALSE;

  filterx_named_body_index_calls(self->block);
  _infer_block_types(self);
  self->scope_var_layout = filterx_scope_variable_layout_new(self->block);
  self->scope_var_layout->read_only = !filterx_expr_has_effect(self->block, FXE_WRITE);
  _compile_block(self, cfg);
  return TRUE;
}

/* the body is shared by every pipe referencing it and every call, so it is
 * not compiled by the JIT as the block of a pipe */
static gboolean
_initialize_body_reference(LogFilterXPipe *self)
{
  GlobalConfig *cfg = log_pipe_get_config(&self->super);
  FilterXNamedBody *body = filterx_named_body_lookup(cfg, self->body_name);

  if (!body)
    {
      msg_error("Error initializing FilterX block, no FilterX body with this name",
                evt_tag_str("name", self->body_name),
                log_pipe_location_tag(&self->super));
      return FALSE;
    }

  if (!filterx_named_body_init(body, cfg))
    return FALSE;

  self->body = filterx_named_body_ref(body);
  self->block = filterx_expr_ref(filterx_named_body_get_block(body));
  self->scope_var_layout = filterx_named_body_get_layout(body);
  return TRUE;
}

static gboolean
log_filterx_pipe_init(LogPipe *s)
{
  LogFilterXPipe *self = (LogFilterXPipe *) s;
  GlobalConfig *cfg = log_pipe_get_config(s);

  if (!self->name)
    self->name = cfg_tree_get_rule_name(&cfg->tree, ENC_FILTER, s->expr_node);

  FilterXEvalContext compile_context;
  filterx_eval_begin_compile(&compile_context, cfg);
  compile_context.pipe = s;

  gboolean success = self->body_name ? _initialize_body_reference(self) : _initialize_block(self, &compile_context);
  if (!success)
    filterx_eval_dump_errors("FILTERX ERROR");

  filterx_eval_end_compile(&compile_context);
  return success;
}

static gboolean
_setup_jit_exec(LogPipe *s)
{
  LogFilterXPipe *self = (LogFilterXPipe *) s;
  GlobalConfig *cfg = log_pipe_get_config(s);

  FilterXJIT *jit = filterx_config_get(cfg)->jit;
  if (!jit || self->body)
    return TRUE;

  GError *error = NULL;
  gchar block_name[1024];
  FilterXJITAddress addr = filterx_jit_lookup(jit, _jit_block_name(self, block_name, G_N_ELEMENTS(block_name)), &error);
  if (!addr)
    {
      msg_warning("FilterX JIT block symbol lookup failed, falling back to interpreted evaluation",
                  evt_tag_str("block", self->name),
                  log_pipe_location_tag(s),
                  evt_tag_str("error", error ? error->message : "unknown"));
      g_clear_error(&error);
      return TRUE;
    }

  self->jit_exec = (FilterXJITExecFunc) (guintptr) addr;
  return TRUE;
}

static gboolean
log_filterx_pipe_deinit(LogPipe *s)
{
  LogFilterXPipe *self = (LogFilterXPipe *) s;
  GlobalConfig *cfg = log_pipe_get_config(s);

  if (self->body)
    {
      self->scope_var_layout = NULL;
      filterx_expr_unref(self->block);
      self->block = NULL;
      filterx_named_body_deinit(self->body, cfg);
      filterx_named_body_unref(self->body);
      self->body = NULL;
      return TRUE;
    }

  filterx_scope_variable_layout_free(self->scope_var_layout);
  self->scope_var_layout = NULL;

  filterx_expr_deinit(self->block, cfg);
  return TRUE;
}

static void
log_filterx_pipe_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  LogFilterXPipe *self = (LogFilterXPipe *) s;
  FilterXEvalContext eval_context;
  FilterXEvalContext *previous_context = path_options->filterx_context;

  FXSS_INC(pipes_queued);
  if (previous_context)
    FXSS_INC(pipes_with_parent_context);
  if (s->pipe_next && s->pipe_next->queue == log_filterx_pipe_queue)
    FXSS_INC(pipes_next_is_filterx);
  LogMessagePin pin = log_msg_pin_payload(msg);
  FILTERX_EVAL_BEGIN_CONTEXT(eval_context, previous_context, msg, self->scope_var_layout)
  {
    FilterXEvalResult eval_res;
    LogPathOptions local_path_options;

    path_options = log_path_options_chain(&local_path_options, path_options);
    eval_context.path_options = path_options;
    eval_context.pipe = s;

    msg_trace(">>>>>> filterx rule evaluation begin",
              evt_tag_str("rule", self->name),
              log_pipe_location_tag(s),
              evt_tag_msg_reference(eval_context.msg));

    eval_res = filterx_eval_exec(&eval_context, self->block, self->jit_exec);

    msg_trace("<<<<<< filterx rule evaluation result",
              filterx_format_eval_result(eval_res),
              evt_tag_str("rule", self->name),
              log_pipe_location_tag(s),
              evt_tag_int("dirty", filterx_scope_is_dirty(eval_context.scope)),
              evt_tag_msg_reference(eval_context.msg));

    local_path_options.filterx_context = &eval_context;
    switch (eval_res)
      {
      case FXE_SUCCESS:
        log_pipe_forward_msg(s, eval_context.msg, path_options);
        break;

      case FXE_FAILURE:
        log_path_options_mark_unmatched(path_options);
      /* FALLTHROUGH */
      case FXE_DROP:
        log_msg_drop(eval_context.msg, path_options, AT_PROCESSED);
        break;

      default:
        g_assert_not_reached();
        break;
      }
  }
  FILTERX_EVAL_END_CONTEXT(eval_context);
  log_msg_unpin_payload(msg, pin);
}

static LogPipe *
log_filterx_pipe_clone(LogPipe *s)
{
  LogFilterXPipe *self = (LogFilterXPipe *) s;
  LogPipe *cloned;

  if (self->body_name)
    cloned = log_filterx_pipe_new_body_reference(self->body_name, s->cfg);
  else
    cloned = log_filterx_pipe_new(filterx_expr_ref(self->block), s->cfg);
  ((LogFilterXPipe *)cloned)->name = g_strdup(self->name);
  return cloned;
}

static void
log_filterx_pipe_free(LogPipe *s)
{
  LogFilterXPipe *self = (LogFilterXPipe *) s;

  g_free(self->name);
  g_free(self->body_name);
  filterx_expr_unref(self->block);
  log_pipe_free_method(s);
}

LogPipe *
log_filterx_pipe_new(FilterXExpr *block, GlobalConfig *cfg)
{
  LogFilterXPipe *self = g_new0(LogFilterXPipe, 1);

  log_pipe_init_instance(&self->super, cfg);
  self->super.plugin_name = g_strdup("filterx");
  self->super.flags = (self->super.flags | PIF_CONFIG_RELATED);
  self->super.init = log_filterx_pipe_init;
  self->super.deinit = log_filterx_pipe_deinit;
  self->super.post_config_init = _setup_jit_exec;
  self->super.queue = log_filterx_pipe_queue;
  self->super.free_fn = log_filterx_pipe_free;
  self->super.clone = log_filterx_pipe_clone;
  self->block = block;
  return &self->super;
}

/* filterx("name"); in a log path, see LogFilterXPipe.body */
LogPipe *
log_filterx_pipe_new_body_reference(const gchar *body_name, GlobalConfig *cfg)
{
  LogFilterXPipe *self = (LogFilterXPipe *) log_filterx_pipe_new(NULL, cfg);

  self->body_name = g_strdup(body_name);
  return &self->super;
}
