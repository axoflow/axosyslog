/*
 * Copyright (c) 2018 Balabit
 * Copyright (c) 2013 Gergely Nagy <algernon@balabit.hu>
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
#include "libtest/parameterized.h"

#include "cfg-tree.h"
#include "apphook.h"
#include "logmsg/logmsg.h"
#include "logmpx.h"
#include "logpipe.h"

/*
 * The Always Pipe. Always returns the same thing at init time.
 */

typedef struct
{
  LogPipe super;

  gboolean return_value;
  gboolean init_called;
  gboolean deinit_called;
} AlmightyAlwaysPipe;

/*
 * Helper functions
 */

static gboolean
almighty_always_pipe_init (LogPipe *s)
{
  AlmightyAlwaysPipe *self = (AlmightyAlwaysPipe *)s;

  self->init_called = TRUE;
  return self->return_value;
}

static gboolean
almighty_always_pipe_deinit (LogPipe *s)
{
  AlmightyAlwaysPipe *self = (AlmightyAlwaysPipe *)s;

  self->deinit_called = TRUE;
  return TRUE;
}

static LogPipe *
almighty_always_pipe_new (gboolean return_value)
{
  AlmightyAlwaysPipe *self;

  self = g_new0 (AlmightyAlwaysPipe, 1);

  log_pipe_init_instance (&self->super, NULL);

  self->super.init = almighty_always_pipe_init;
  self->super.deinit = almighty_always_pipe_deinit;

  self->return_value = return_value;

  return &self->super;
}

static AlmightyAlwaysPipe *
create_and_attach_almighty_pipe (CfgTree *tree, gboolean pipe_value)
{
  AlmightyAlwaysPipe *pipe;

  pipe = (AlmightyAlwaysPipe *)almighty_always_pipe_new (pipe_value);
  cfg_tree_add_object (tree, log_expr_node_new_pipe (&pipe->super, NULL));

  return pipe;
}

/*
 * Tests
 */
typedef struct _PipeParameter
{
  gboolean always_pipe_value;
  gboolean tree_start_expected;
  gboolean tree_stop_expected;
  gboolean was_init_called;
  gboolean was_deinit_called;
} PipeParameter;

static PipeParameter test_data_list[] =
{
  {.always_pipe_value = TRUE, .tree_start_expected = TRUE, .tree_stop_expected = TRUE, .was_init_called = TRUE, .was_deinit_called = TRUE},
  {.always_pipe_value = FALSE, .tree_start_expected = FALSE, .tree_stop_expected = TRUE, .was_init_called = TRUE, .was_deinit_called = FALSE}
};

StaticParameterizedTest(PipeParameter *test_data, test_data_list, cfg_tree, test_pipe_init)
{
  CfgTree tree;
  AlmightyAlwaysPipe *pipe;

  cfg_tree_init_instance(&tree, NULL);

  pipe = create_and_attach_almighty_pipe(&tree, test_data->always_pipe_value);

  cr_assert(cfg_tree_compile (&tree));

  cr_assert(eq(int, cfg_tree_start(&tree), test_data->tree_start_expected),
            "cfg_tree_start() did not return the expected value");
  cr_assert(eq(int, cfg_tree_stop(&tree), test_data->tree_stop_expected),
            "cfg_tree_stop() did not return the epxected value");

  cr_assert(eq(int, pipe->init_called, test_data->was_init_called),
            "->init was called state");
  cr_assert(eq(int, pipe->deinit_called, test_data->was_deinit_called),
            "->deinit was called state");

  cfg_tree_free_instance(&tree);
}

Test(cfg_tree, test_pipe_init_multi_success)
{
  CfgTree tree;

  cfg_tree_init_instance (&tree, NULL);

  create_and_attach_almighty_pipe (&tree, TRUE);
  create_and_attach_almighty_pipe (&tree, TRUE);
  create_and_attach_almighty_pipe (&tree, TRUE);

  cr_assert(cfg_tree_compile (&tree));

  cr_assert(cfg_tree_start (&tree),
            "Starting a tree of all-good nodes works");
  cr_assert(cfg_tree_stop (&tree),
            "Stopping a tree of all-good nodes works");

  cfg_tree_free_instance (&tree);
}

Test(cfg_tree, test_pipe_init_multi_with_bad_node)
{
  AlmightyAlwaysPipe *pipe1, *pipe2, *pipe3;
  CfgTree tree;

  cfg_tree_init_instance (&tree, NULL);

  pipe1 = create_and_attach_almighty_pipe (&tree, TRUE);
  pipe2 = create_and_attach_almighty_pipe (&tree, FALSE);
  pipe3 = create_and_attach_almighty_pipe (&tree, TRUE);

  cr_assert(cfg_tree_compile (&tree));

  cr_assert(not(cfg_tree_start (&tree)),
            "Starting a tree of all-good nodes works");
  cr_assert(cfg_tree_stop (&tree),
            "Stopping a tree of all-good nodes works");

  cr_assert(pipe1->init_called,
            "The initializer of the first good pipe is called");
  cr_assert(pipe2->init_called,
            "The initializer of the bad pipe is called");
  cr_assert(not(pipe3->init_called),
            "The initializer of the second good pipe is NOT called");

  cr_assert(pipe1->deinit_called,
            "The deinitializer of the first good pipe is called");
  cr_assert(not(pipe2->deinit_called),
            "The deinitializer of the bad pipe is NOT called");
  cr_assert(not(pipe3->deinit_called),
            "The deinitializer of the second good pipe is NOT called");

  cfg_tree_free_instance (&tree);
}

/*
 * The tests below send a message through a compiled
 *
 *     if (c1) { b1; } elif (c2) { b2; } elif (c3) { b3; } else { else; };
 *     after;
 *
 * where each name is a RoutePipe, which adds itself to the route of the
 * message.  The compound form is the same without the conditions:
 *
 *     if { b1; } elif { b2; } elif { b3; } else { else; };
 *     after;
 */
typedef struct _ElifChainParameter
{
  gboolean compound;
  gboolean without_else;
  guint32 log_path_flags;
  guint32 b2_flags;

  /* names of pipes */
  const gchar *unmatching;
  const gchar *unreachable;

  const gchar *expected_route;
  gboolean expected_matched;
} ElifChainParameter;

typedef struct _RoutePipe
{
  LogPipe super;
  const gchar *name;
  const ElifChainParameter *param;
} RoutePipe;

static GString *init_order;
static GString *route;
static gint num_acks;

/* no pipe has a name that is a part of another one */
static gboolean
_is_listed(const gchar *names, const gchar *name)
{
  return names && strstr(names, name);
}

static void
_append_name(GString *names, const gchar *name)
{
  g_string_append_printf(names, "%s%s", names->len ? " " : "", name);
}

static gboolean
_route_pipe_init(LogPipe *s)
{
  RoutePipe *self = (RoutePipe *) s;

  _append_name(init_order, self->name);
  return TRUE;
}

static void
_route_pipe_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  RoutePipe *self = (RoutePipe *) s;

  _append_name(route, self->name);

  if (_is_listed(self->param->unreachable, self->name) && log_path_options_may_reject(path_options))
    {
      log_path_options_mark_rejected(path_options);
      log_msg_drop(msg, path_options, AT_PROCESSED);
      return;
    }

  if (_is_listed(self->param->unmatching, self->name))
    {
      log_path_options_mark_unmatched(path_options);
      log_msg_drop(msg, path_options, AT_PROCESSED);
      return;
    }

  log_pipe_forward_msg(s, msg, path_options);
}

static LogExprNode *
_create_route_pipe(const ElifChainParameter *param, const gchar *name)
{
  RoutePipe *self = g_new0(RoutePipe, 1);

  log_pipe_init_instance(&self->super, NULL);
  self->super.init = _route_pipe_init;
  self->super.queue = _route_pipe_queue;
  self->name = name;
  self->param = param;
  return log_expr_node_new_pipe(&self->super, NULL);
}

static LogExprNode *
_create_conditional(const ElifChainParameter *param, const gchar *condition, const gchar *branch, guint32 flags)
{
  LogExprNode *block = log_expr_node_new_log(_create_route_pipe(param, branch), flags, NULL);

  if (param->compound)
    return log_expr_node_new_compound_conditional(block, NULL);
  return log_expr_node_new_simple_conditional(_create_route_pipe(param, condition), block, NULL);
}

/* returns the pipe in front of the chain */
static LogPipe *
_start_elif_chain(CfgTree *tree, const ElifChainParameter *param)
{
  LogExprNode *chain = _create_conditional(param, "c1", "b1", 0);
  log_expr_node_conditional_set_false_branch_of_the_last_if(chain, _create_conditional(param, "c2", "b2",
                                                            param->b2_flags));
  log_expr_node_conditional_set_false_branch_of_the_last_if(chain, _create_conditional(param, "c3", "b3", 0));
  if (!param->without_else)
    {
      LogExprNode *else_block = log_expr_node_new_log(_create_route_pipe(param, "else"), 0, NULL);
      log_expr_node_conditional_set_false_branch_of_the_last_if(chain, else_block);
    }

  init_order = g_string_new("");
  route = g_string_new("");

  LogPipe *start = log_pipe_new(NULL);
  LogExprNode *log_path = log_expr_node_new_pipe(start, NULL);
  log_expr_node_append_tail(log_path, chain);
  log_expr_node_append_tail(log_path, _create_route_pipe(param, "after"));

  cfg_tree_init_instance(tree, NULL);
  cfg_tree_add_object(tree, log_expr_node_new_log(log_path, param->log_path_flags, NULL));
  cr_assert(cfg_tree_compile(tree));
  cr_assert(cfg_tree_start(tree));
  return start;
}

static void
_stop_elif_chain(CfgTree *tree)
{
  cr_assert(cfg_tree_stop(tree));
  cfg_tree_free_instance(tree);
  g_string_free(init_order, TRUE);
  g_string_free(route, TRUE);
}

static void
_count_ack(LogMessage *msg, AckType ack_type)
{
  num_acks++;
}

static ElifChainParameter elif_chain_params[] =
{
  /* the first condition that matches selects the branch */
  { .expected_route = "c1 b1 after", .expected_matched = TRUE },
  { .unmatching = "c1", .expected_route = "c1 c2 b2 after", .expected_matched = TRUE },
  { .unmatching = "c1 c2", .expected_route = "c1 c2 c3 b3 after", .expected_matched = TRUE },
  { .unmatching = "c1 c2 c3", .expected_route = "c1 c2 c3 else after", .expected_matched = TRUE },
  { .without_else = TRUE, .unmatching = "c1 c2 c3", .expected_route = "c1 c2 c3 after", .expected_matched = TRUE },

  /* a drop after the condition is not a reason to try the next branch */
  { .unmatching = "c1 b2", .expected_route = "c1 c2 b2", .expected_matched = FALSE },
  { .unmatching = "c1 c2 c3 else", .expected_route = "c1 c2 c3 else", .expected_matched = FALSE },
  { .unmatching = "c1 after", .expected_route = "c1 c2 b2 after", .expected_matched = FALSE },

  /* the first branch that matches as a whole is selected */
  { .compound = TRUE, .unmatching = "b1", .expected_route = "b1 b2 after", .expected_matched = TRUE },
  { .compound = TRUE, .unmatching = "b1 b2 b3", .expected_route = "b1 b2 b3 else after", .expected_matched = TRUE },
  { .compound = TRUE, .unmatching = "b1 b2 b3 else", .expected_route = "b1 b2 b3 else", .expected_matched = FALSE },
  { .compound = TRUE, .unmatching = "b1 after", .expected_route = "b1 b2 after", .expected_matched = FALSE },

  /* a fallback branch is tried if the message is not delivered by what follows it in the chain */
  { .b2_flags = LC_FALLBACK, .unmatching = "c1", .expected_route = "c1 c3 b3 after", .expected_matched = TRUE },
  { .b2_flags = LC_FALLBACK, .unmatching = "c1 b3", .expected_route = "c1 c3 b3 c2 b2 after", .expected_matched = TRUE },

  /* with destination-failover an unreachable branch hands the message to the next one, and the last one keeps it */
  {
    .compound = TRUE, .log_path_flags = LC_DESTINATION_FAILOVER,
    .unreachable = "b1 b2 b3 else", .expected_route = "b1 b2 b3 else after", .expected_matched = TRUE
  },
  {
    .compound = TRUE, .log_path_flags = LC_DESTINATION_FAILOVER, .b2_flags = LC_FALLBACK,
    .unreachable = "b1 b2 b3 else", .expected_route = "b1 b3 else b2 after", .expected_matched = TRUE
  },
};

StaticParameterizedTest(ElifChainParameter *param, elif_chain_params, cfg_tree, test_route_in_an_elif_chain)
{
  CfgTree tree;
  LogPipe *start = _start_elif_chain(&tree, param);

  gboolean matched = TRUE;
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT;
  path_options.matched = &matched;

  LogMessage *msg = log_msg_new_empty();
  msg->ack_func = _count_ack;
  log_msg_add_ack(msg, &path_options);
  log_pipe_queue(start, msg, &path_options);

  cr_assert(eq(str, route->str, (gchar *) param->expected_route));
  cr_assert(eq(int, matched, param->expected_matched));
  cr_assert(eq(int, num_acks, 1));

  _stop_elif_chain(&tree);
}

/* cfg_tree_get_rule_name() numbers the anonymous rules, e.g. #anon-filter0,
 * in this order.  Their metrics have the name as a label. */
Test(cfg_tree, test_init_order_in_an_elif_chain)
{
  ElifChainParameter param = { 0 };
  CfgTree tree;
  _start_elif_chain(&tree, &param);

  cr_assert(eq(str, init_order->str, "b1 b2 b3 else c3 c2 c1 after"));

  _stop_elif_chain(&tree);
}

Test(cfg_tree, test_branches_of_an_elif_chain_are_in_one_multiplexer)
{
  ElifChainParameter param = { .compound = TRUE };
  CfgTree tree;
  LogPipe *start = _start_elif_chain(&tree, &param);
  LogMultiplexer *mpx = (LogMultiplexer *) start->pipe_next;

  cr_assert(eq(uint, mpx->next_hops->len, 4));

  _stop_elif_chain(&tree);
}

static void
setup(void)
{
  app_startup();
}

static void
teardown(void)
{
  app_shutdown();
}

TestSuite(cfg_tree, .init = setup, .fini = teardown);
