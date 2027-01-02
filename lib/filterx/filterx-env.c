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

#include "filterx/filterx-env.h"
#include "filterx/filterx-eval.h"

static FilterXObject *
_get_object(FilterXObjectDeduplicator *self, const gchar *key)
{
  FilterXEnvironment *env = (FilterXEnvironment *) self->user_data;

  return g_hash_table_lookup(env->deduplicated_objects, key);
}

static void
_add_object(FilterXObjectDeduplicator *self, gchar *key, FilterXObject *object)
{
  FilterXEnvironment *env = (FilterXEnvironment *) self->user_data;

  g_hash_table_insert(env->deduplicated_objects, key, object);
}

void
filterx_env_deduplicator_init(FilterXObjectDeduplicator *self, FilterXEnvironment *env)
{
  self->get = _get_object;
  self->add = _add_object;
  self->user_data = env;
}

static void
_keep_object(FilterXObjectFreezer *self, FilterXObject *object)
{
  FilterXEnvironment *env = (FilterXEnvironment *) self->user_data;

  g_ptr_array_add(env->frozen_objects, object);
}

void
filterx_env_freezer_init(FilterXObjectFreezer *self, FilterXEnvironment *env)
{
  self->keep = _keep_object;
  self->user_data = env;
}

static void
_prepare_for_object_freeze_or_dedup(FilterXEnvironment *self)
{
  if (!self->frozen_objects)
    self->frozen_objects = g_ptr_array_new();
  if (!self->deduplicated_objects)
    self->deduplicated_objects = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

static void
_destroy_frozen_objects(GPtrArray *frozen_objects)
{
  /* keep all objects "FROZEN" and force call their destructor */
  for (gsize i = 0; i < frozen_objects->len; i++)
    {
      FilterXObject *o = (FilterXObject *) g_ptr_array_index(frozen_objects, i);
      o->type->free_fn(o);
    }
  /* we now have the empty shells, let's free them */
  for (gsize i = 0; i < frozen_objects->len; i++)
    {
      FilterXObject *o = (FilterXObject *) g_ptr_array_index(frozen_objects, i);
      filterx_free_object(o);
    }
  g_ptr_array_unref(frozen_objects);
}

void
filterx_env_dedup_object(FilterXEnvironment *self, FilterXObject **object)
{
  _prepare_for_object_freeze_or_dedup(self);

  /* deduplicate */
  FilterXObjectDeduplicator dedup;
  filterx_env_deduplicator_init(&dedup, self);
  filterx_object_dedup(object, &dedup);
}

void
filterx_env_freeze_object(FilterXEnvironment *self, FilterXObject **object)
{
  filterx_env_dedup_object(self, object);

  /* freeze */
  FilterXObjectFreezer freezer;
  filterx_env_freezer_init(&freezer, self);
  filterx_object_freeze(*object, &freezer);
}

FilterXEnvironment *
filterx_env_new(void)
{
  FilterXEnvironment *self = g_new0(FilterXEnvironment, 1);

  g_atomic_counter_set(&self->ref_cnt, 1);
  self->weak_refs = g_ptr_array_new_full(32, (GDestroyNotify) filterx_eval_release_weak_ref);
  return self;
}

void
filterx_env_unref(FilterXEnvironment *self)
{
  if (!self || !g_atomic_counter_dec_and_test(&self->ref_cnt))
    return;

  /* compile time allocations that were never frozen are released here */
  FilterXEvalContext context;
  filterx_eval_begin_restricted_context(&context, self);
  g_ptr_array_unref(self->weak_refs);
  filterx_eval_end_restricted_context(&context);
  if (self->deduplicated_objects)
    g_hash_table_unref(self->deduplicated_objects);
  if (self->frozen_objects)
    _destroy_frozen_objects(self->frozen_objects);
  g_free(self);
}
