/*
 * TEMPORARY instrumentation for measuring FilterXScope behaviour, not for merging.
 */
#ifndef FILTERX_SCOPE_STATS_H
#define FILTERX_SCOPE_STATS_H

#include <glib.h>

#define FXSS_DEPTH_BUCKETS 18

typedef struct _FilterXScopeStats
{
  guint64 lookups;
  guint64 lookups_for_overwrite;
  guint64 pulls;
  guint64 pulls_found[FXSS_DEPTH_BUCKETS];
  guint64 pulls_not_found;
  guint64 pulls_not_found_levels;
  guint64 pulls_stale;
  guint64 pulls_move, pulls_copy, pulls_without_value;
  guint64 pulls_copy_with_value;
  guint64 pulls_borrow;
  guint64 scopes;
  guint64 scope_layout_slots;
  guint64 scope_used_slots;
  guint64 scope_layout_hist[8];
  guint64 pipes_queued;
  guint64 pipes_next_is_filterx;
  guint64 pipes_with_parent_context;
  guint64 forks_begun;
} FilterXScopeStats;

extern FilterXScopeStats filterx_scope_stats;

/* the switch: 1 counts, 0 compiles the counters out */
#define FILTERX_SCOPE_STATS 0

#if FILTERX_SCOPE_STATS
#define FXSS_INC(field) __atomic_fetch_add(&filterx_scope_stats.field, 1, __ATOMIC_RELAXED)
#define FXSS_ADD(field, n) __atomic_fetch_add(&filterx_scope_stats.field, (n), __ATOMIC_RELAXED)
#define FXSS_REGISTER_DUMP() filterx_scope_stats_register_dump()
#else
#define FXSS_INC(field) do { } while (0)
#define FXSS_ADD(field, n) do { } while (0)
#define FXSS_REGISTER_DUMP() do { } while (0)
#endif

void filterx_scope_stats_register_dump(void);
/* per multiplexer: a fork begun by @mpx, and a copying pull caused by it */
void filterx_scope_stats_fork(gpointer mpx);
void filterx_scope_stats_fork_copy(gpointer mpx);

#endif
