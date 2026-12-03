/*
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

#ifndef FILTERX_ENV_H_INCLUDED
#define FILTERX_ENV_H_INCLUDED

#include "filterx/filterx-object.h"

/*
 * What is frozen into an environment lives as long as the environment: the
 * literals of a configuration, or a stashed object (FilterXStashedObject).
 * Its reference count is atomic, anyone on any thread can keep it alive,
 * e.g.  an evaluation with filterx_eval_keep_env_alive().
 */
typedef struct _FilterXEnvironment
{
  GAtomicCounter ref_cnt;
  GPtrArray *frozen_objects;
  GHashTable *deduplicated_objects;
  GPtrArray *weak_refs;
} FilterXEnvironment;

void filterx_env_dedup_object(FilterXEnvironment *self, FilterXObject **object);
void filterx_env_freeze_object(FilterXEnvironment *self, FilterXObject **object);

FilterXEnvironment *filterx_env_new(void);
void filterx_env_unref(FilterXEnvironment *self);

static inline FilterXEnvironment *
filterx_env_ref(FilterXEnvironment *self)
{
  g_atomic_counter_inc(&self->ref_cnt);
  return self;
}

#endif
