/*
 * Copyright (c) 2002-2012 Balabit
 * Copyright (c) 1998-2012 Balázs Scheidler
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

#include "logmpx.h"
#include "filterx/filterx-scope-stats.h"


void
log_multiplexer_add_next_hop(LogMultiplexer *self, LogPipe *next_hop)
{
  g_ptr_array_add(self->next_hops, next_hop);
}

void
log_multiplexer_disable_delivery_propagation(LogMultiplexer *self)
{
  self->delivery_propagation = FALSE;
}

/* the last alternative of flags(destination-failover), the next_hop tried
 * last: the last fallback branch if there's one, as those are only tried
 * once every other branch failed */
static gint
_find_failover_fallback(LogMultiplexer *self)
{
  if (!(self->super.flags & PIF_DESTINATION_FAILOVER))
    return -1;

  for (gint i = self->next_hops->len - 1; i >= 0; i--)
    {
      LogPipe *next_hop = g_ptr_array_index(self->next_hops, i);

      if (!self->fallback_exists || (next_hop->flags & PIF_BRANCH_FALLBACK))
        return i;
    }
  return -1;
}

/* The rest of the path after our branches only passes the message on until
 * it is dropped, e.g. it is the end of the junctions we are in, like that of
 * log { destination(d); };. It does not look at the message or at the filterx
 * state, so it is not an arc of its own: our branches do not need to keep
 * them for it. */
static gboolean
_rest_of_path_is_empty(LogMultiplexer *self)
{
  for (LogPipe *p = self->super.pipe_next; p; p = p->pipe_next)
    {
      if (p->queue != log_pipe_forward_msg)
        return FALSE;
      if (p->flags & (PIF_SYNC_FILTERX_TO_MSG | PIF_CONFIG_RELATED))
        return FALSE;
    }
  return TRUE;
}

/* The last branch we deliver to, if nothing runs after it that needs the
 * filterx state of our fork: no fallback branch may follow it, it does not
 * fail over to anything and the rest of the path is empty.  That branch
 * does not have to keep the state, so the fork ends right before it, and
 * the branch moves the variables instead of copying them. */
static gint
_find_last_arc(LogMultiplexer *self)
{
  if (self->fallback_exists || (self->super.flags & PIF_DESTINATION_FAILOVER))
    return -1;
  if (self->super.pipe_next && !self->rest_of_path_is_empty)
    return -1;
  return (gint) self->next_hops->len - 1;
}

static gboolean
log_multiplexer_init(LogPipe *s)
{
  LogMultiplexer *self = (LogMultiplexer *) s;
  gint i;

  for (i = 0; i < self->next_hops->len; i++)
    {
      LogPipe *branch_head = g_ptr_array_index(self->next_hops, i);
      LogPipe *p;

      for (p = branch_head; p; p = p->pipe_next)
        {
          branch_head->flags |= (p->flags & PIF_BRANCH_PROPERTIES);
        }

      if (branch_head->flags & PIF_BRANCH_FALLBACK)
        {
          self->fallback_exists = TRUE;
        }
    }
  self->failover_fallback = _find_failover_fallback(self);
  self->rest_of_path_is_empty = _rest_of_path_is_empty(self);
  self->last_arc = _find_last_arc(self);
  return TRUE;
}

static gboolean
log_multiplexer_deinit(LogPipe *self)
{
  return TRUE;
}

static gboolean
_has_multiple_arcs(LogMultiplexer *self)
{
  gboolean rest_of_path_is_an_arc = self->super.pipe_next && !self->rest_of_path_is_empty;
  gint num_arcs = self->next_hops->len + (rest_of_path_is_an_arc ? 1 : 0);
  return num_arcs > 1;
}

static void
log_multiplexer_queue(LogPipe *s, LogMessage *msg, const LogPathOptions *path_options)
{
  LogMultiplexer *self = (LogMultiplexer *) s;
  gint i;
  gboolean matched;
  LogPathOptions local_path_options;
  LogPathDelivery delivery_outcome;
  gboolean delivered = FALSE;
  gint fallback;
  FilterXFork fork = { NULL };

  log_path_options_push_junction(&local_path_options, &matched, path_options);

  if (_has_multiple_arcs(self))
    {
      /* if we are delivering to multiple branches, we need to sync the
       * filterx state with our message and also need to make everything
       * write protected so that changes in those branches don't overwrite
       * data we still need */

      filterx_eval_begin_fork(&fork, path_options->filterx_context, &msg, path_options);
      if (fork.scope)
        {
          FXSS_INC(forks_begun);
#if FILTERX_SCOPE_STATS
          fork.scope->fork_owner = self;
          filterx_scope_stats_fork(self);
#endif
        }
      log_msg_write_protect(msg);
    }
  for (fallback = 0; (fallback == 0) || (fallback == 1 && self->fallback_exists && !delivered); fallback++)
    {
      for (i = 0; i < self->next_hops->len; i++)
        {
          LogPipe *next_hop = g_ptr_array_index(self->next_hops, i);

          if (G_UNLIKELY(fallback == 0 && (next_hop->flags & PIF_BRANCH_FALLBACK) != 0))
            {
              continue;
            }
          else if (G_UNLIKELY(fallback && (next_hop->flags & PIF_BRANCH_FALLBACK) == 0))
            {
              continue;
            }

          if (G_UNLIKELY(self->super.flags & PIF_DESTINATION_FAILOVER))
            {
              /* flags(destination-failover) handling, make sure we collect
               * the delivery outcome for embedded log paths */

              if (i == self->failover_fallback)
                {
                  /* the last branch has nowhere to fail over to, it buffers
                   * normally (or how our parent mpx instructs us) */
                  local_path_options.delivery = path_options->delivery;
                }
              else
                {
                  delivery_outcome = LOG_PATH_DELIVERY_PENDING;
                  local_path_options.delivery = &delivery_outcome;
                }
            }

          /* a final branch reaching the end of the junction ends the fork */
          local_path_options.filterx_fork = (next_hop->flags & PIF_BRANCH_FINAL) ? &fork : NULL;

          /* nothing needs the state of the fork after the last branch */
          if (i == self->last_arc)
            filterx_eval_end_fork(&fork);

          matched = TRUE;
          log_msg_add_ack(msg, &local_path_options);
          log_pipe_queue(next_hop, log_msg_ref(msg), &local_path_options);

          if (G_UNLIKELY(local_path_options.delivery == &delivery_outcome))
            {
              /* a failover alternative: a rejection fails over to the next one
               * even if the alternative matched otherwise, an acceptance
               * decides the enclosing alternative (if any) too */
              if (delivery_outcome == LOG_PATH_DELIVERY_REJECTED)
                matched = FALSE;
              else if (delivery_outcome == LOG_PATH_DELIVERY_ACCEPTED)
                log_path_options_mark_accepted(path_options);
            }

          if (matched)
            {
              delivered = TRUE;
              if (G_UNLIKELY(next_hop->flags & PIF_BRANCH_FINAL))
                break;
            }
        }
    }

  /* NOTE: non of our multiplexed next-hops delivered this message, let's
   * propagate this result.  But only if we don't have a "next".  If we do,
   * that would be responsible for doing the same, for instance if it is a
   * filter.
   *
   * There are three distinct cases where LogMultiplexer is used:
   *
   *   1) at the tail of a LogSource, where the multiplexer is used to
   *   dispatch messages along all log statements that reference the
   *   specific source.  In this case pipe_next is NULL, only next_hops are
   *   used to connect parallel branches
   *
   *   2) as the head element of a junction, in this case pipe_next is NULL,
   *   next_hops contain the branches of the junction.  Subsequent LogPipes
   *   in the current sequence are attached at the "join_pipe" which is
   *   connected to all parallel branches of the junction.
   *
   *   3) when we connect the logpath to destinations.  In this case
   *   next_hops contain the destinations we want to deliver to.  pipe_next
   *   is used to continue along the current logpath.
   *
   * Conceptually, the matched value we propagate to our parent logpath
   * determines if our parent considers this message matched or not matched
   * by this element.
   *
   *   - If we did match (e.g. delivered == TRUE), nothing is to be done.
   *
   *   - If we did not match (e.g.  delivered == FALSE), we may need to
   *   propagate this result to our parent by setting
   *   (*path_options->matched) to FALSE, see log_path_options_mark_unmatched().
   *
   * In the cases of 1) and 2) we perform a filtering function and we want
   * to tell our parent that we did NOT match so it can attempt another
   * route. We need to set matched to FALSE;
   *
   * In the case of 3) we dispatched to one or more destinations and even if
   * those destinations drop our message on the floor, we are not interested
   * unless flags(destination-failover) is set along the path.  Normally,
   * destination-failover is not set, so "matched" will be determined by all
   * filtering elements on the log path and we are not one of them.  In case
   * we are doing failover delivery, we become a filtering element, similar
   * to 1) and 2).
   *
   * We differentiate between the various cases based on the values of
   * self->delivery_propagation and path_options->delivery.
   *
   *  - self->delivery_propagation is set during compilation to FALSE if we
   *    are dispatching to destinations or TRUE for all other cases.
   *
   *  - path_options->delivery is set by a parent junction in case
   *    flags(destination-failover) was specified, it is also inherited
   *    through nesting.  Once a destination accepted the message, the
   *    failover is decided: log_path_options_may_reject() returns FALSE.
   */

  /* all branches were run, the rest of the path is the only one left */
  filterx_eval_end_fork(&fork);

  if (self->delivery_propagation)
    {
      /* cases 1) and 2) */
      if (!delivered)
        log_path_options_mark_unmatched(path_options);
      log_pipe_forward_msg(s, msg, path_options);
    }
  else if (G_UNLIKELY(log_path_options_may_reject(path_options) &&
                      (!delivered || *path_options->delivery == LOG_PATH_DELIVERY_REJECTED)))
    {
      /* case 3) with failover mode: a destination rejected the message, or
       * filtered it out, and no destination on this alternative accepted
       * it so far (an accepting driver marks the delivery accepted
       * itself).  We need to trigger a failover to the next alternative in
       * our parent junction where flags(destination-failover) was
       * specified: record the rejection there, but leave "matched" alone,
       * as it may point outside the alternative.  We should not deliver
       * the same message along pipe_next, we drop it instead.
       *
       * If a destination did accept the message (here or earlier on the
       * path), the rest of the path executes normally: the destinations
       * chained after it can't reject the message anymore, thus they
       * can't trigger a failover in the parent.
       */
      log_path_options_mark_rejected(path_options);
      log_msg_drop(msg, path_options, AT_PROCESSED);
    }
  else
    {
      /* case 3) without failover mode, with the failover decided, or a
       * destination that matched without reaching a driver (e.g. an empty
       * one): it decided nothing, the message continues along the path */
      log_pipe_forward_msg(s, msg, path_options);
    }
}

#if FILTERX_SCOPE_STATS
#include "cfg-tree.h"
#include <stdio.h>

typedef struct
{
  gchar *desc;
  guint64 forks, copies;
} MpxForkStats;

static gchar *
_describe_mpx(LogMultiplexer *m)
{
  if (!m)
    return g_strdup("(unknown owner)");
  gchar loc[256] = "?";
  if (m->super.expr_node)
    log_expr_node_format_location(m->super.expr_node, loc, sizeof(loc));
  GString *d = g_string_new("hops=");
  for (guint h = 0; h < m->next_hops->len; h++)
    {
      LogPipe *hop = g_ptr_array_index(m->next_hops, h);
      g_string_append_printf(d, "%s%s%s", h ? "," : "",
                             (hop->flags & PIF_BRANCH_FINAL) ? "F" : "-",
                             (hop->flags & PIF_BRANCH_FALLBACK) ? "B" : "");
    }
  g_string_append_printf(d, " pipe_next=%s rest_empty=%d last_arc=%d loc=%s",
                         m->super.pipe_next ? "yes" : "no", m->rest_of_path_is_empty, m->last_arc, loc);
  return g_string_free(d, FALSE);
}

static GHashTable *mpx_fork_stats;
static GMutex mpx_fork_stats_lock;

static MpxForkStats *
_mpx_fork_stats(gpointer mpx)
{
  if (!mpx_fork_stats)
    mpx_fork_stats = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
  MpxForkStats *st = g_hash_table_lookup(mpx_fork_stats, mpx);
  if (!st)
    {
      st = g_new0(MpxForkStats, 1);
      st->desc = _describe_mpx(mpx);
      g_hash_table_insert(mpx_fork_stats, mpx, st);
    }
  return st;
}

static gint
_cmp_copies(gconstpointer a, gconstpointer b)
{
  const MpxForkStats *x = *(MpxForkStats **) a, *y = *(MpxForkStats **) b;
  if (x->copies != y->copies)
    return x->copies < y->copies ? 1 : -1;
  return x->forks < y->forks ? 1 : (x->forks > y->forks ? -1 : 0);
}

static void
_mpx_fork_stats_dump(void)
{
  if (!mpx_fork_stats)
    return;
  GPtrArray *all = g_ptr_array_new();
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, mpx_fork_stats);
  while (g_hash_table_iter_next(&it, &k, &v))
    g_ptr_array_add(all, v);
  g_ptr_array_sort(all, _cmp_copies);
  for (guint i = 0; i < all->len && i < 40; i++)
    {
      MpxForkStats *st = g_ptr_array_index(all, i);
      fprintf(stderr, "FXSS mpx copies=%" G_GUINT64_FORMAT " forks=%" G_GUINT64_FORMAT " %s\n", st->copies, st->forks, st->desc);
    }
  g_ptr_array_free(all, TRUE);
}

void
filterx_scope_stats_fork(gpointer mpx)
{
  static gsize registered;
  if (g_once_init_enter(&registered))
    {
      atexit(_mpx_fork_stats_dump);
      g_once_init_leave(&registered, 1);
    }
  g_mutex_lock(&mpx_fork_stats_lock);
  _mpx_fork_stats(mpx)->forks++;
  g_mutex_unlock(&mpx_fork_stats_lock);
}

void
filterx_scope_stats_fork_copy(gpointer mpx)
{
  g_mutex_lock(&mpx_fork_stats_lock);
  _mpx_fork_stats(mpx)->copies++;
  g_mutex_unlock(&mpx_fork_stats_lock);
}
#endif

static void
log_multiplexer_free(LogPipe *s)
{
  LogMultiplexer *self = (LogMultiplexer *) s;

  g_ptr_array_free(self->next_hops, TRUE);
  log_pipe_free_method(s);
}

static void
log_multiplexer_walk(LogPipe *s, LogPathWalkFunc func, gpointer user_data)
{
  LogMultiplexer *self = (LogMultiplexer *) s;
  for (gsize i = 0; i < self->next_hops->len; i++)
    {
      LogPipe *next_hop = (LogPipe *) g_ptr_array_index(self->next_hops, i);
      if (func(s, PIW_NEXT_HOP, next_hop, user_data))
        log_pipe_walk(next_hop, func, user_data);
    }
  return log_pipe_walk_method(s, func, user_data);
}

LogMultiplexer *
log_multiplexer_new(GlobalConfig *cfg)
{
  LogMultiplexer *self = g_new0(LogMultiplexer, 1);

  log_pipe_init_instance(&self->super, cfg);
  self->super.init = log_multiplexer_init;
  self->super.deinit = log_multiplexer_deinit;
  self->super.queue = log_multiplexer_queue;
  self->super.walk = log_multiplexer_walk;
  self->super.free_fn = log_multiplexer_free;
  self->next_hops = g_ptr_array_new();
  self->delivery_propagation = TRUE;
  log_pipe_add_info(&self->super, "multiplexer");
  return self;
}
