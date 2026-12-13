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
#include <criterion/new/assert.h>

#include "logmpx.h"
#include "apphook.h"
#include "filterx/filterx-eval.h"

/* a mock destination pipe standing in for a real driver: when "down", it
 * behaves the way a real destination (log_threaded_dest_driver_queue(),
 * afsocket_dd_reject_if_unreachable()) behaves once it considers itself
 * unreachable while handling a message that arrived via a
 * flags(destination-failover) branch -- reject via
 * log_path_options_mark_rejected() and drop, instead of accepting the
 * message. It only does this when log_path_options_may_reject() allows it,
 * exactly mirroring how a real
 * driver never rejects like this for ordinary (non-failover) use of the
 * same destination. This test exercises LogMultiplexer's branch-selection
 * loop directly, standing in for that driver-level decision.
 *
 * NOTE: this does NOT exercise the real compiled pipe graph, where every
 * destination reference is wrapped in its own "mpx(destination-reference)"
 * multiplexer (cfg_tree_compile_reference(), ENC_DESTINATION case) and a
 * named destination's own body is wrapped in a second
 * "mpx(destination-junction)" (cfg_tree_compile_junction(), ENC_DESTINATION
 * case). Both of those disable delivery propagation unconditionally, same
 * as for any ordinary destination -- what makes a destination's rejection
 * reach back through them anyway for a destination-failover branch is
 * path_options->delivery itself (see LogMultiplexer.queue()),
 * exercised directly further below; verifying it against an actual
 * compiled configuration is left to the light/functional tests. */
typedef struct _FailoverMockPipe
{
  LogPipe super;
  GPtrArray *captured_messages;
  gboolean down;
  /* a destination driver, not a filterx block or other non-delivering pipe */
  gboolean driver;
  gboolean last_seen_may_reject;
} FailoverMockPipe;

static void
_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  FailoverMockPipe *self = (FailoverMockPipe *) s;

  self->last_seen_may_reject = log_path_options_may_reject(path_options);

  if (self->down && self->last_seen_may_reject)
    {
      log_path_options_mark_rejected(path_options);
      log_msg_drop(msg, path_options, AT_PROCESSED);
      return;
    }

  g_ptr_array_add(self->captured_messages, log_msg_ref(msg));
  if (self->driver)
    log_path_options_mark_accepted(path_options);
  log_pipe_forward_msg(s, msg, path_options);
}

static void
_free(LogPipe *s)
{
  FailoverMockPipe *self = (FailoverMockPipe *) s;

  g_ptr_array_free(self->captured_messages, TRUE);
  log_pipe_free_method(s);
}

static FailoverMockPipe *
_failover_mock_pipe_new(GlobalConfig *cfg, gboolean down)
{
  FailoverMockPipe *self = g_new0(FailoverMockPipe, 1);

  log_pipe_init_instance(&self->super, cfg);
  self->super.queue = _queue;
  self->super.free_fn = _free;
  self->captured_messages = g_ptr_array_new_full(0, (GDestroyNotify) log_msg_unref);
  self->down = down;
  self->driver = TRUE;
  return self;
}

static FailoverMockPipe *
_non_driver_pipe_new(void)
{
  FailoverMockPipe *self = _failover_mock_pipe_new(NULL, FALSE);

  self->driver = FALSE;
  return self;
}

/* mirrors what cfg-tree does for flags(destination-failover): the
 * alternatives are final branches of a multiplexer marked with
 * PIF_DESTINATION_FAILOVER */
static LogMultiplexer *
_create_destination_failover_mpx(GlobalConfig *cfg, LogPipe **branches, gint n)
{
  LogMultiplexer *mpx = log_multiplexer_new(cfg);

  mpx->super.flags |= PIF_DESTINATION_FAILOVER;
  for (gint i = 0; i < n; i++)
    {
      branches[i]->flags |= PIF_BRANCH_FINAL;
      log_pipe_init(branches[i]);
      log_multiplexer_add_next_hop(mpx, branches[i]);
    }
  cr_assert(log_pipe_init(&mpx->super));
  return mpx;
}

static void
_queue_empty_message(LogPipe *pipe)
{
  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  LogMessage *msg = log_msg_new_empty();

  log_pipe_queue(pipe, msg, &path_options);
}

static void
_free_pipe(LogPipe *pipe)
{
  log_pipe_deinit(pipe);
  log_pipe_unref(pipe);
}

Test(logmpx, destination_failover_routes_to_first_reachable_branch)
{
  FailoverMockPipe *branches[3] =
  {
    _failover_mock_pipe_new(NULL, TRUE),
    _failover_mock_pipe_new(NULL, FALSE),
    _failover_mock_pipe_new(NULL, FALSE),
  };
  LogPipe *pipes[3] = { &branches[0]->super, &branches[1]->super, &branches[2]->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 3);

  _queue_empty_message(&mpx->super);

  cr_assert(eq(uint, branches[0]->captured_messages->len, 0), "the down primary must not accept the message");
  cr_assert(eq(uint, branches[1]->captured_messages->len, 1), "the first branch that accepts gets the message");
  cr_assert(eq(uint, branches[2]->captured_messages->len, 0),
            "later branches are not tried once an earlier one accepted");

  _free_pipe(&mpx->super);
  for (gint i = 0; i < 3; i++)
    _free_pipe(pipes[i]);
}

Test(logmpx, destination_failover_last_branch_buffers_when_every_other_is_down)
{
  FailoverMockPipe *branches[2] =
  {
    _failover_mock_pipe_new(NULL, TRUE),
    _failover_mock_pipe_new(NULL, TRUE),
  };
  LogPipe *pipes[2] = { &branches[0]->super, &branches[1]->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(eq(uint, branches[0]->captured_messages->len, 0));
  cr_assert(branches[0]->last_seen_may_reject, "a branch followed by another one may reject");
  cr_assert(not(branches[1]->last_seen_may_reject), "the last branch has nowhere to fail over to");
  cr_assert(eq(uint, branches[1]->captured_messages->len, 1), "so it accepts (and buffers) the message instead");

  _free_pipe(&mpx->super);
  for (gint i = 0; i < 2; i++)
    _free_pipe(pipes[i]);
}

Test(logmpx, destination_failover_switches_when_reachability_changes)
{
  FailoverMockPipe *branches[2] =
  {
    _failover_mock_pipe_new(NULL, FALSE),
    _failover_mock_pipe_new(NULL, FALSE),
  };
  LogPipe *pipes[2] = { &branches[0]->super, &branches[1]->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);
  cr_assert(eq(uint, branches[0]->captured_messages->len, 1));
  cr_assert(eq(uint, branches[1]->captured_messages->len, 0));

  branches[0]->down = TRUE;
  _queue_empty_message(&mpx->super);
  cr_assert(eq(uint, branches[0]->captured_messages->len, 1), "no more messages routed to the now-down primary");
  cr_assert(eq(uint, branches[1]->captured_messages->len, 1), "new messages follow to the secondary");

  branches[0]->down = FALSE;
  _queue_empty_message(&mpx->super);
  cr_assert(eq(uint, branches[0]->captured_messages->len, 2), "failback happens as soon as the primary is reachable");
  cr_assert(eq(uint, branches[1]->captured_messages->len, 1));

  _free_pipe(&mpx->super);
  for (gint i = 0; i < 2; i++)
    _free_pipe(pipes[i]);
}

Test(logmpx, destination_failover_last_branch_is_a_fallback_branch_if_there_is_one)
{
  FailoverMockPipe *fallback = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *primary = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, TRUE);

  fallback->super.flags |= PIF_BRANCH_FALLBACK;
  LogPipe *pipes[3] = { &fallback->super, &primary->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 3);

  _queue_empty_message(&mpx->super);

  cr_assert(secondary->last_seen_may_reject, "the fallback branch is tried after the secondary");
  cr_assert(eq(uint, secondary->captured_messages->len, 0));
  cr_assert(not(fallback->last_seen_may_reject));
  cr_assert(eq(uint, fallback->captured_messages->len, 1));

  _free_pipe(&mpx->super);
  for (gint i = 0; i < 3; i++)
    _free_pipe(pipes[i]);
}

Test(logmpx, destination_failover_is_not_set_by_an_unmarked_multiplexer)
{
  FailoverMockPipe *first = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *second = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *mpx = log_multiplexer_new(NULL);

  log_pipe_init(&first->super);
  log_pipe_init(&second->super);
  log_multiplexer_add_next_hop(mpx, &first->super);
  log_multiplexer_add_next_hop(mpx, &second->super);
  cr_assert(log_pipe_init(&mpx->super));

  _queue_empty_message(&mpx->super);

  cr_assert(not(first->last_seen_may_reject));
  cr_assert(not(second->last_seen_may_reject));

  _free_pipe(&mpx->super);
  _free_pipe(&first->super);
  _free_pipe(&second->super);
}

Test(logmpx, destination_failover_last_branch_of_a_nested_failover_may_reject_if_the_outer_one_has_alternatives)
{
  /* outer: [inner: [a, b], c] -- b is last in inner, but outer can still
   * try c, so b must keep rejecting */
  FailoverMockPipe *a = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *b = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *c = _failover_mock_pipe_new(NULL, FALSE);
  LogPipe *inner_pipes[2] = { &a->super, &b->super };
  LogMultiplexer *inner = _create_destination_failover_mpx(NULL, inner_pipes, 2);
  LogPipe *outer_pipes[2] = { &inner->super, &c->super };
  LogMultiplexer *outer = _create_destination_failover_mpx(NULL, outer_pipes, 2);

  _queue_empty_message(&outer->super);

  cr_assert(b->last_seen_may_reject);
  cr_assert(eq(uint, b->captured_messages->len, 0));
  cr_assert(eq(uint, c->captured_messages->len, 1));

  _free_pipe(&outer->super);
  _free_pipe(&inner->super);
  _free_pipe(&a->super);
  _free_pipe(&b->super);
  _free_pipe(&c->super);
}

Test(logmpx, destination_failover_last_branch_of_a_nested_failover_buffers_in_the_outer_last_branch)
{
  /* outer: [a, inner: [b, c]] -- c is last in both */
  FailoverMockPipe *a = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *b = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *c = _failover_mock_pipe_new(NULL, TRUE);
  LogPipe *inner_pipes[2] = { &b->super, &c->super };
  LogMultiplexer *inner = _create_destination_failover_mpx(NULL, inner_pipes, 2);
  LogPipe *outer_pipes[2] = { &a->super, &inner->super };
  LogMultiplexer *outer = _create_destination_failover_mpx(NULL, outer_pipes, 2);

  _queue_empty_message(&outer->super);

  cr_assert(b->last_seen_may_reject);
  cr_assert(not(c->last_seen_may_reject));
  cr_assert(eq(uint, c->captured_messages->len, 1));

  _free_pipe(&outer->super);
  _free_pipe(&inner->super);
  _free_pipe(&a->super);
  _free_pipe(&b->super);
  _free_pipe(&c->super);
}

Test(logmpx, destination_failover_rejection_propagates_through_a_delivery_propagation_disabled_multiplexer)
{
  /* mirrors the real compiled shape for a destination reference: the
   * failover multiplexer -> mpx_ref ("mpx(destination-reference)", which
   * disables delivery propagation) -> leaf (the actual driver, down).  The
   * rejection must still reach the failover multiplexer, so that it tries
   * the next alternative. */
  FailoverMockPipe *leaf = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *mpx_ref = log_multiplexer_new(NULL);

  log_multiplexer_disable_delivery_propagation(mpx_ref);
  log_pipe_init(&leaf->super);
  log_multiplexer_add_next_hop(mpx_ref, &leaf->super);

  LogPipe *pipes[2] = { &mpx_ref->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(leaf->last_seen_may_reject, "the flag must reach the driver through mpx_ref");
  cr_assert(eq(uint, leaf->captured_messages->len, 0));
  cr_assert(eq(uint, secondary->captured_messages->len, 1),
            "the rejection must reach the failover multiplexer despite mpx_ref disabling delivery propagation");

  _free_pipe(&mpx->super);
  _free_pipe(&mpx_ref->super);
  _free_pipe(&leaf->super);
  _free_pipe(&secondary->super);
}

Test(logmpx, destination_failover_rejection_stops_the_rest_of_the_alternative)
{
  /* failover multiplexer -> mpx_ref -> leaf (down), with mpx_ref's
   * pipe_next standing in for whatever follows the destination on the
   * same alternative (e.g. a filterx block updating a metric).  A rejected
   * message must not reach it. */
  FailoverMockPipe *leaf = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *after_leaf = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *mpx_ref = log_multiplexer_new(NULL);

  log_multiplexer_disable_delivery_propagation(mpx_ref);
  log_pipe_init(&leaf->super);
  log_pipe_init(&after_leaf->super);
  log_multiplexer_add_next_hop(mpx_ref, &leaf->super);
  log_pipe_append(&mpx_ref->super, &after_leaf->super);

  LogPipe *pipes[2] = { &mpx_ref->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);
  cr_assert(eq(uint, leaf->captured_messages->len, 0));
  cr_assert(eq(uint, after_leaf->captured_messages->len, 0),
            "a rejected message must not continue along the alternative");
  cr_assert(eq(uint, secondary->captured_messages->len, 1));

  leaf->down = FALSE;
  _queue_empty_message(&mpx->super);
  cr_assert(eq(uint, leaf->captured_messages->len, 1));
  cr_assert(eq(uint, after_leaf->captured_messages->len, 1), "an accepted message continues along the alternative");
  cr_assert(eq(uint, secondary->captured_messages->len, 1));

  _free_pipe(&mpx->super);
  _free_pipe(&mpx_ref->super);
  _free_pipe(&leaf->super);
  _free_pipe(&after_leaf->super);
  _free_pipe(&secondary->super);
}

Test(logmpx, destination_failover_unreachable_destination_without_failover_continues_the_path)
{
  /* the same shape without flags(destination-failover): the destination
   * never rejects, the rest of the path always sees the message */
  FailoverMockPipe *leaf = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *after_leaf = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *mpx_ref = log_multiplexer_new(NULL);

  log_multiplexer_disable_delivery_propagation(mpx_ref);
  log_pipe_init(&leaf->super);
  log_pipe_init(&after_leaf->super);
  log_multiplexer_add_next_hop(mpx_ref, &leaf->super);
  log_pipe_append(&mpx_ref->super, &after_leaf->super);
  cr_assert(log_pipe_init(&mpx_ref->super));

  _queue_empty_message(&mpx_ref->super);
  cr_assert(eq(uint, leaf->captured_messages->len, 1));
  cr_assert(eq(uint, after_leaf->captured_messages->len, 1));

  _free_pipe(&mpx_ref->super);
  _free_pipe(&leaf->super);
  _free_pipe(&after_leaf->super);
}

/* a destination (block) the way cfg-tree compiles it: a multiplexer with
 * delivery propagation disabled, its drivers as next_hops */
static LogMultiplexer *
_create_destination_mpx(FailoverMockPipe **drivers, gint n)
{
  LogMultiplexer *mpx = log_multiplexer_new(NULL);

  log_multiplexer_disable_delivery_propagation(mpx);
  for (gint i = 0; i < n; i++)
    {
      log_pipe_init(&drivers[i]->super);
      log_multiplexer_add_next_hop(mpx, &drivers[i]->super);
    }
  cr_assert(log_pipe_init(&mpx->super));
  return mpx;
}

Test(logmpx, destination_failover_is_cleared_after_a_successful_delivery_for_a_chained_destination)
{
  /* failover: [ first -> second, secondary ], first accepts, second is
   * down: second taps an alternative that already delivered, so it must
   * buffer instead of rejecting, and there is no failover */
  FailoverMockPipe *first_driver = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *second_driver = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *first = _create_destination_mpx(&first_driver, 1);
  LogMultiplexer *second = _create_destination_mpx(&second_driver, 1);

  log_pipe_append(&first->super, &second->super);

  LogPipe *pipes[2] = { &first->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(first_driver->last_seen_may_reject);
  cr_assert(eq(uint, first_driver->captured_messages->len, 1));
  cr_assert(not(second_driver->last_seen_may_reject),
            "a destination chained after a successful one must not reject");
  cr_assert(eq(uint, second_driver->captured_messages->len, 1), "so it accepts (and buffers) the message");
  cr_assert(eq(uint, secondary->captured_messages->len, 0), "no failover once the alternative delivered");

  _free_pipe(&mpx->super);
  _free_pipe(&first->super);
  _free_pipe(&second->super);
  _free_pipe(&first_driver->super);
  _free_pipe(&second_driver->super);
  _free_pipe(&secondary->super);
}

static void
_assert_destination_block_with_one_driver_down_delivers(gboolean down_driver_first)
{
  /* failover: [ destination { a; b; }, secondary ], one of a/b is down */
  FailoverMockPipe *down = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *up = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *drivers[2] = { down_driver_first ? down : up, down_driver_first ? up : down };
  LogMultiplexer *block = _create_destination_mpx(drivers, 2);
  LogPipe *pipes[2] = { &block->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(eq(uint, up->captured_messages->len, 1));
  cr_assert(eq(uint, secondary->captured_messages->len, 0),
            "the drivers of a destination are equivalent, one accepting means delivered");
  if (down_driver_first)
    {
      cr_assert(down->last_seen_may_reject, "nothing was delivered yet when the down driver was tried");
      cr_assert(eq(uint, down->captured_messages->len, 0));
    }
  else
    {
      cr_assert(not(down->last_seen_may_reject),
                "the message was delivered before the down driver was tried");
      cr_assert(eq(uint, down->captured_messages->len, 1), "so it buffers");
    }

  _free_pipe(&mpx->super);
  _free_pipe(&block->super);
  _free_pipe(&down->super);
  _free_pipe(&up->super);
  _free_pipe(&secondary->super);
}

Test(logmpx, destination_failover_destination_block_delivers_if_a_later_driver_accepts)
{
  _assert_destination_block_with_one_driver_down_delivers(TRUE);
}

Test(logmpx, destination_failover_destination_block_delivers_if_an_earlier_driver_accepts)
{
  _assert_destination_block_with_one_driver_down_delivers(FALSE);
}

Test(logmpx, destination_failover_destination_block_fails_over_if_every_driver_rejects)
{
  FailoverMockPipe *a = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *b = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *after_block = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *drivers[2] = { a, b };
  LogMultiplexer *block = _create_destination_mpx(drivers, 2);

  log_pipe_init(&after_block->super);
  log_pipe_append(&block->super, &after_block->super);

  LogPipe *pipes[2] = { &block->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(eq(uint, a->captured_messages->len, 0));
  cr_assert(eq(uint, b->captured_messages->len, 0));
  cr_assert(eq(uint, after_block->captured_messages->len, 0));
  cr_assert(eq(uint, secondary->captured_messages->len, 1));

  _free_pipe(&mpx->super);
  _free_pipe(&block->super);
  _free_pipe(&a->super);
  _free_pipe(&b->super);
  _free_pipe(&after_block->super);
  _free_pipe(&secondary->super);
}

/* a junction of parallel log {} branches the way cfg-tree compiles it: a
 * multiplexer with delivery propagation enabled */
static LogMultiplexer *
_create_log_junction(LogPipe **branches, gint n)
{
  LogMultiplexer *mpx = log_multiplexer_new(NULL);

  for (gint i = 0; i < n; i++)
    {
      log_pipe_init(branches[i]);
      log_multiplexer_add_next_hop(mpx, branches[i]);
    }
  cr_assert(log_pipe_init(&mpx->super));
  return mpx;
}

Test(logmpx, destination_failover_parallel_branch_without_destination_does_not_stop_the_failover)
{
  /* failover: [ log { log { filterx { true; }; }; log { destination(primary); }; }, secondary ]
   * with primary down: the matching parallel branch delivers nowhere, the
   * alternative must still fail over */
  FailoverMockPipe *matching_branch = _non_driver_pipe_new();
  FailoverMockPipe *primary_driver = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *primary = _create_destination_mpx(&primary_driver, 1);
  LogPipe *branches[2] = { &matching_branch->super, &primary->super };
  LogMultiplexer *junction = _create_log_junction(branches, 2);
  LogPipe *pipes[2] = { &junction->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(eq(uint, matching_branch->captured_messages->len, 1));
  cr_assert(primary_driver->last_seen_may_reject, "a matching branch is not a delivery");
  cr_assert(eq(uint, primary_driver->captured_messages->len, 0));
  cr_assert(eq(uint, secondary->captured_messages->len, 1), "the rejection must fail the alternative over");

  _free_pipe(&mpx->super);
  _free_pipe(&junction->super);
  _free_pipe(&primary->super);
  _free_pipe(&matching_branch->super);
  _free_pipe(&primary_driver->super);
  _free_pipe(&secondary->super);
}

static void
_assert_parallel_destinations_with_one_down_deliver(gboolean down_branch_first)
{
  /* failover: [ log { log { destination(a); }; log { destination(b); }; }, secondary ],
   * one of a/b is down */
  FailoverMockPipe *down_driver = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *up_driver = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *down = _create_destination_mpx(&down_driver, 1);
  LogMultiplexer *up = _create_destination_mpx(&up_driver, 1);
  LogPipe *down_first[2] = { &down->super, &up->super };
  LogPipe *up_first[2] = { &up->super, &down->super };
  LogPipe **branches = down_branch_first ? down_first : up_first;
  LogMultiplexer *junction = _create_log_junction(branches, 2);
  LogPipe *pipes[2] = { &junction->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(eq(uint, up_driver->captured_messages->len, 1));
  cr_assert(eq(uint, secondary->captured_messages->len, 0),
            "parallel destinations are equivalent, one accepting means delivered");
  if (down_branch_first)
    {
      cr_assert(down_driver->last_seen_may_reject, "nothing was delivered yet when the down branch was tried");
      cr_assert(eq(uint, down_driver->captured_messages->len, 0));
    }
  else
    {
      cr_assert(not(down_driver->last_seen_may_reject), "the message was delivered before the down branch was tried");
      cr_assert(eq(uint, down_driver->captured_messages->len, 1), "so it buffers instead of duplicating the message");
    }

  _free_pipe(&mpx->super);
  _free_pipe(&junction->super);
  _free_pipe(&down->super);
  _free_pipe(&up->super);
  _free_pipe(&down_driver->super);
  _free_pipe(&up_driver->super);
  _free_pipe(&secondary->super);
}

Test(logmpx, destination_failover_parallel_destinations_deliver_if_a_later_one_accepts)
{
  _assert_parallel_destinations_with_one_down_deliver(TRUE);
}

Test(logmpx, destination_failover_parallel_destinations_deliver_if_an_earlier_one_accepts)
{
  _assert_parallel_destinations_with_one_down_deliver(FALSE);
}

Test(logmpx, destination_failover_accepting_nested_alternative_makes_the_enclosing_one_accept)
{
  /* outer: [ inner: [ a, b ] -> c, d ], a accepts, c is down: c follows a
   * successful delivery of the enclosing alternative, it must buffer */
  FailoverMockPipe *a_driver = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *b_driver = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *c_driver = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *d = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *a = _create_destination_mpx(&a_driver, 1);
  LogMultiplexer *b = _create_destination_mpx(&b_driver, 1);
  LogMultiplexer *c = _create_destination_mpx(&c_driver, 1);
  LogPipe *inner_pipes[2] = { &a->super, &b->super };
  LogMultiplexer *inner = _create_destination_failover_mpx(NULL, inner_pipes, 2);

  /* the rest of the enclosing alternative after the inner failover */
  log_pipe_append(&inner->super, &c->super);

  LogPipe *outer_pipes[2] = { &inner->super, &d->super };
  LogMultiplexer *outer = _create_destination_failover_mpx(NULL, outer_pipes, 2);

  _queue_empty_message(&outer->super);

  cr_assert(eq(uint, a_driver->captured_messages->len, 1));
  cr_assert(eq(uint, b_driver->captured_messages->len, 0));
  cr_assert(not(c_driver->last_seen_may_reject));
  cr_assert(eq(uint, c_driver->captured_messages->len, 1));
  cr_assert(eq(uint, d->captured_messages->len, 0));

  _free_pipe(&outer->super);
  _free_pipe(&inner->super);
  _free_pipe(&a->super);
  _free_pipe(&b->super);
  _free_pipe(&c->super);
  _free_pipe(&a_driver->super);
  _free_pipe(&b_driver->super);
  _free_pipe(&c_driver->super);
  _free_pipe(&d->super);
}

Test(logmpx, destination_failover_rejection_after_a_conditional_midpoint_does_not_reach_the_enclosing_path)
{
  /* log {
   *   log { if (filter) { destination(primary); } else { destination(secondary); }; flags(destination-failover); };
   *   log { destination(fallback); flags(fallback); };
   * };
   * with primary down: the else branch delivers, the enclosing path matched,
   * so its fallback branch must not get the message */
  FailoverMockPipe *primary_driver = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  FailoverMockPipe *fallback = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *primary = _create_destination_mpx(&primary_driver, 1);
  LogPipe *midpoint = log_pipe_new(NULL);

  midpoint->flags |= PIF_CONDITIONAL_MIDPOINT;
  log_pipe_append(midpoint, &primary->super);

  LogPipe *alternatives[2] = { midpoint, &secondary->super };
  LogMultiplexer *conditional = _create_destination_failover_mpx(NULL, alternatives, 2);

  fallback->super.flags |= PIF_BRANCH_FALLBACK;
  LogPipe *branches[2] = { &conditional->super, &fallback->super };
  LogMultiplexer *enclosing = _create_log_junction(branches, 2);

  _queue_empty_message(&enclosing->super);

  cr_assert(eq(uint, primary_driver->captured_messages->len, 0));
  cr_assert(eq(uint, secondary->captured_messages->len, 1));
  cr_assert(eq(uint, fallback->captured_messages->len, 0),
            "a rejection is a delivery outcome, it must not mark the enclosing path unmatched");

  _free_pipe(&enclosing->super);
  _free_pipe(&conditional->super);
  _free_pipe(midpoint);
  _free_pipe(&primary->super);
  _free_pipe(&primary_driver->super);
  _free_pipe(&secondary->super);
  _free_pipe(&fallback->super);
}

Test(logmpx, destination_failover_destination_without_a_driver_does_not_accept)
{
  /* failover: [ log { destination(d_ref); destination(primary); }, secondary ]
   * where d_ref reaches no driver (e.g. destination d_ref { };) and primary
   * is down: d_ref delivered nowhere, primary may still reject */
  FailoverMockPipe *d_ref_body = _non_driver_pipe_new();
  FailoverMockPipe *primary_driver = _failover_mock_pipe_new(NULL, TRUE);
  FailoverMockPipe *secondary = _failover_mock_pipe_new(NULL, FALSE);
  LogMultiplexer *d_ref = _create_destination_mpx(&d_ref_body, 1);
  LogMultiplexer *primary = _create_destination_mpx(&primary_driver, 1);

  log_pipe_append(&d_ref->super, &primary->super);

  LogPipe *pipes[2] = { &d_ref->super, &secondary->super };
  LogMultiplexer *mpx = _create_destination_failover_mpx(NULL, pipes, 2);

  _queue_empty_message(&mpx->super);

  cr_assert(eq(uint, d_ref_body->captured_messages->len, 1));
  cr_assert(primary_driver->last_seen_may_reject, "a destination without a driver is not a delivery");
  cr_assert(eq(uint, primary_driver->captured_messages->len, 0));
  cr_assert(eq(uint, secondary->captured_messages->len, 1));

  _free_pipe(&mpx->super);
  _free_pipe(&d_ref->super);
  _free_pipe(&primary->super);
  _free_pipe(&d_ref_body->super);
  _free_pipe(&primary_driver->super);
  _free_pipe(&secondary->super);
}

/* records whether the scope of the filterx context it sees is a fork
 * point, then rejects the message or passes it on */
typedef struct _ForkProbePipe
{
  LogPipe super;
  gboolean reject;
  GArray *fork_points;
} ForkProbePipe;

static void
_fork_probe_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  ForkProbePipe *self = (ForkProbePipe *) s;
  gboolean fork_point = filterx_scope_is_fork_point(path_options->filterx_context->scope);

  g_array_append_val(self->fork_points, fork_point);
  if (self->reject)
    {
      if (path_options->matched)
        *path_options->matched = FALSE;
      log_msg_drop(msg, path_options, AT_PROCESSED);
      return;
    }
  log_pipe_forward_msg(s, msg, path_options);
}

static void
_fork_probe_free(LogPipe *s)
{
  ForkProbePipe *self = (ForkProbePipe *) s;

  g_array_free(self->fork_points, TRUE);
  log_pipe_free_method(s);
}

typedef struct _ForkTestGraph
{
  GPtrArray *pipes;
  FilterXScope *scope;
  FilterXEvalContext context;
} ForkTestGraph;

static void
_fork_test_graph_init(ForkTestGraph *graph)
{
  graph->pipes = g_ptr_array_new();
  graph->scope = filterx_scope_new(NULL, NULL);
  memset(&graph->context, 0, sizeof(graph->context));
  graph->context.scope = graph->scope;
}

static LogPipe *
_add_pipe(ForkTestGraph *graph, LogPipe *pipe, gint32 flags, LogPipe *pipe_next)
{
  pipe->flags |= flags;
  log_pipe_append(pipe, pipe_next);
  g_ptr_array_add(graph->pipes, pipe);
  return pipe;
}

static ForkProbePipe *
_add_probe(ForkTestGraph *graph, gint32 flags, gboolean reject, LogPipe *pipe_next)
{
  ForkProbePipe *self = g_new0(ForkProbePipe, 1);

  log_pipe_init_instance(&self->super, NULL);
  self->super.queue = _fork_probe_queue;
  self->super.free_fn = _fork_probe_free;
  self->reject = reject;
  self->fork_points = g_array_new(FALSE, FALSE, sizeof(gboolean));
  return (ForkProbePipe *) _add_pipe(graph, &self->super, flags, pipe_next);
}

static LogPipe *
_add_junction_end(ForkTestGraph *graph, LogPipe *pipe_next)
{
  return _add_pipe(graph, log_pipe_new(NULL), PIF_JUNCTION_END, pipe_next);
}

static LogMultiplexer *
_add_mpx(ForkTestGraph *graph, LogPipe *first_branch, LogPipe *second_branch)
{
  LogMultiplexer *mpx = log_multiplexer_new(NULL);

  log_multiplexer_add_next_hop(mpx, first_branch);
  log_multiplexer_add_next_hop(mpx, second_branch);
  return (LogMultiplexer *) _add_pipe(graph, &mpx->super, 0, NULL);
}

/* a destination reference: a single branch, and the rest of the path */
static LogMultiplexer *
_add_reference_mpx(ForkTestGraph *graph, LogPipe *branch, LogPipe *pipe_next)
{
  LogMultiplexer *mpx = log_multiplexer_new(NULL);

  log_multiplexer_add_next_hop(mpx, branch);
  return (LogMultiplexer *) _add_pipe(graph, &mpx->super, 0, pipe_next);
}

static void
_fork_test_graph_run(ForkTestGraph *graph, LogPipe *head)
{
  for (guint i = 0; i < graph->pipes->len; i++)
    cr_assert(log_pipe_init(g_ptr_array_index(graph->pipes, i)));

  LogPathOptions path_options = LOG_PATH_OPTIONS_INIT_NOACK;
  path_options.filterx_context = &graph->context;
  log_pipe_queue(head, log_msg_new_empty(), &path_options);
}

static void
_fork_test_graph_free(ForkTestGraph *graph)
{
  for (guint i = 0; i < graph->pipes->len; i++)
    _free_pipe(g_ptr_array_index(graph->pipes, i));
  g_ptr_array_free(graph->pipes, TRUE);
  filterx_scope_free(graph->scope);
}

static void
_assert_fork_points(ForkProbePipe *probe, const gboolean *expected, guint n)
{
  cr_assert(eq(uint, probe->fork_points->len, n));
  for (guint i = 0; i < n; i++)
    cr_assert(eq(int, g_array_index(probe->fork_points, gboolean, i), expected[i]), "message #%d", i);
}

#define assert_fork_points(probe, ...) \
  do { \
    const gboolean __expected[] = { __VA_ARGS__ }; \
    _assert_fork_points(probe, __expected, G_N_ELEMENTS(__expected)); \
  } while (0)

Test(logmpx, filterx_fork_ends_where_a_final_branch_reaches_the_end_of_the_junction)
{
  /* if { branch } else { other }; after */
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *after = _add_probe(&graph, 0, FALSE, NULL);
  LogPipe *junction_end = _add_junction_end(&graph, &after->super);
  ForkProbePipe *branch = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, junction_end);
  ForkProbePipe *other = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, junction_end);
  LogMultiplexer *mpx = _add_mpx(&graph, &branch->super, &other->super);

  _fork_test_graph_run(&graph, &mpx->super);

  assert_fork_points(branch, TRUE);
  assert_fork_points(other);
  assert_fork_points(after, FALSE);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_stays_for_the_next_branch_if_a_final_branch_fails_before_the_end_of_the_junction)
{
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *after = _add_probe(&graph, 0, FALSE, NULL);
  LogPipe *junction_end = _add_junction_end(&graph, &after->super);
  ForkProbePipe *failing = _add_probe(&graph, PIF_BRANCH_FINAL, TRUE, junction_end);
  ForkProbePipe *other = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, junction_end);
  LogMultiplexer *mpx = _add_mpx(&graph, &failing->super, &other->super);

  _fork_test_graph_run(&graph, &mpx->super);

  /* the fork is there while the failing branch runs; the other one is the last branch, it runs without it */
  assert_fork_points(failing, TRUE);
  assert_fork_points(other, FALSE);
  assert_fork_points(after, FALSE);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_ends_at_the_conditional_midpoint_of_a_final_branch)
{
  /* if (filter) { body } */
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *body = _add_probe(&graph, 0, FALSE, NULL);
  LogPipe *midpoint = _add_pipe(&graph, log_pipe_new(NULL), PIF_CONDITIONAL_MIDPOINT, &body->super);
  ForkProbePipe *filter = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, midpoint);
  ForkProbePipe *other = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, NULL);
  LogMultiplexer *mpx = _add_mpx(&graph, &filter->super, &other->super);

  _fork_test_graph_run(&graph, &mpx->super);

  assert_fork_points(filter, TRUE);
  assert_fork_points(body, FALSE);
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_of_branches_that_are_not_final_lasts_until_every_branch_was_run)
{
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *after = _add_probe(&graph, 0, FALSE, NULL);
  LogPipe *junction_end = _add_junction_end(&graph, &after->super);
  ForkProbePipe *first = _add_probe(&graph, 0, FALSE, junction_end);
  ForkProbePipe *second = _add_probe(&graph, 0, FALSE, junction_end);
  LogMultiplexer *mpx = _add_mpx(&graph, &first->super, &second->super);

  _fork_test_graph_run(&graph, &mpx->super);

  /* the last branch runs without the fork: no other branch needs the state after it */
  assert_fork_points(first, TRUE);
  assert_fork_points(second, FALSE);
  assert_fork_points(after, TRUE, FALSE);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_of_branches_ends_before_the_last_branch_of_a_source)
{
  /* the log paths of a source: no junction end, the last one runs unforked */
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *first = _add_probe(&graph, 0, FALSE, NULL);
  ForkProbePipe *second = _add_probe(&graph, 0, FALSE, NULL);
  LogMultiplexer *mpx = _add_mpx(&graph, &first->super, &second->super);

  _fork_test_graph_run(&graph, &mpx->super);

  assert_fork_points(first, TRUE);
  assert_fork_points(second, FALSE);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_stays_for_the_last_branch_if_a_fallback_may_follow_it)
{
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *first = _add_probe(&graph, 0, TRUE, NULL);
  ForkProbePipe *second = _add_probe(&graph, 0, TRUE, NULL);
  ForkProbePipe *fallback = _add_probe(&graph, PIF_BRANCH_FALLBACK, FALSE, NULL);
  LogMultiplexer *mpx = _add_mpx(&graph, &first->super, &second->super);
  log_multiplexer_add_next_hop(mpx, &fallback->super);

  _fork_test_graph_run(&graph, &mpx->super);

  assert_fork_points(first, TRUE);
  assert_fork_points(second, TRUE);
  assert_fork_points(fallback, TRUE);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_of_an_inner_junction_on_the_same_scope_outlives_the_end_of_the_outer_junction)
{
  /* if { junction { first; second; }; } else { other }; after
   *
   * The first inner branch reaches the end of the outer junction, ending
   * the outer fork, but the inner fork still has to keep the state for the
   * second inner branch. */
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *after = _add_probe(&graph, 0, FALSE, NULL);
  LogPipe *outer_end = _add_junction_end(&graph, &after->super);
  LogPipe *inner_end = _add_junction_end(&graph, outer_end);
  ForkProbePipe *first = _add_probe(&graph, 0, FALSE, inner_end);
  ForkProbePipe *second = _add_probe(&graph, 0, FALSE, inner_end);
  LogMultiplexer *inner = _add_mpx(&graph, &first->super, &second->super);
  inner->super.flags |= PIF_BRANCH_FINAL;
  ForkProbePipe *other = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, outer_end);
  LogMultiplexer *outer = _add_mpx(&graph, &inner->super, &other->super);

  _fork_test_graph_run(&graph, &outer->super);

  /* the second inner branch is the last one of the inner junction, and the
   * first one already ended the outer fork: it runs without a fork */
  assert_fork_points(first, TRUE);
  assert_fork_points(second, FALSE);
  assert_fork_points(after, TRUE, FALSE);
  assert_fork_points(other);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_of_an_outer_junction_on_the_same_scope_outlives_the_end_of_the_inner_junction)
{
  /* junction { if { branch } else { other }; after; } ...
   *
   * The scope is forked already when the inner junction forks it again,
   * only the inner fork ends at the end of the inner junction. */
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *after = _add_probe(&graph, 0, FALSE, NULL);
  LogPipe *junction_end = _add_junction_end(&graph, &after->super);
  ForkProbePipe *branch = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, junction_end);
  ForkProbePipe *other = _add_probe(&graph, PIF_BRANCH_FINAL, FALSE, junction_end);
  LogMultiplexer *mpx = _add_mpx(&graph, &branch->super, &other->super);

  filterx_scope_mark_fork_point(graph.scope);
  _fork_test_graph_run(&graph, &mpx->super);

  assert_fork_points(branch, TRUE);
  assert_fork_points(after, TRUE);
  cr_assert(filterx_scope_is_fork_point(graph.scope));
  filterx_scope_unmark_fork_point(graph.scope);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_fork_of_a_reference_keeps_the_state_for_the_rest_of_the_path)
{
  /* log { destination(d); }; after */
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  ForkProbePipe *after = _add_probe(&graph, 0, FALSE, NULL);
  LogPipe *junction_end = _add_junction_end(&graph, &after->super);
  ForkProbePipe *destination = _add_probe(&graph, 0, FALSE, NULL);
  LogMultiplexer *mpx = _add_reference_mpx(&graph, &destination->super, junction_end);

  _fork_test_graph_run(&graph, &mpx->super);

  assert_fork_points(destination, TRUE);
  assert_fork_points(after, FALSE);
  cr_assert_not(filterx_scope_is_fork_point(graph.scope));
  _fork_test_graph_free(&graph);
}

Test(logmpx, filterx_state_is_not_forked_for_a_rest_of_the_path_that_only_ends_junctions)
{
  /* log { destination(d); }; at the end of the path */
  ForkTestGraph graph;
  _fork_test_graph_init(&graph);

  LogPipe *outer_end = _add_junction_end(&graph, NULL);
  LogPipe *inner_end = _add_junction_end(&graph, outer_end);
  ForkProbePipe *destination = _add_probe(&graph, 0, FALSE, NULL);
  LogMultiplexer *mpx = _add_reference_mpx(&graph, &destination->super, inner_end);

  _fork_test_graph_run(&graph, &mpx->super);

  assert_fork_points(destination, FALSE);
  _fork_test_graph_free(&graph);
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

TestSuite(logmpx, .init = setup, .fini = teardown);
