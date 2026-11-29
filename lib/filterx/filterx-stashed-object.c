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
#include "filterx/filterx-stashed-object.h"
#include "filterx/filterx-eval.h"

/*
 * FilterXStashedObject
 *
 * This is a reference counted wrapper for stashed objects.  A stashed
 * object is a FilterXObject instance that multiple threads can access
 * (read-only!).  This mechanism is used by cached_json_file() to keep
 * loaded JSON representations around.
 *
 * The wrapped object is frozen and is guaranteed to be alive as long as the
 * FilterXStashedObject is alive.  Whenever the object is to be changed
 * (e.g.  JSON is reloaded), the following happens:
 *
 *   - threads currently using the "old" copy will keep a reference to the
 *     old stashed object (filterx_eval_keep_stash_alive())
 *
 *   - a "new" FilterXStashedObject is created, and the stash variable is
 *     updated to the new value.
 *
 *   - a new thread that ends up retrieving the stashed object will use the
 *     "new" copy.
 *
 *   - when all of the "old" using threads exit, the old stashed object is
 *     destroyed, eventually destroying the stashed object as well.
 *
 * NOTE: this currently uses a mutex based update protocol, which could
 * generate contention on the mutex, as all worker threads will acquire the
 * mutex for the duration of the retrieval.
 */
static FilterXStashedObject *
filterx_stashed_object_new(FilterXObject *object, FilterXEnvironment *env)
{
  FilterXStashedObject *self = g_new0(FilterXStashedObject, 1);
  g_atomic_counter_set(&self->ref_cnt, 1);

  filterx_env_move(&self->env, env);
  self->object = object;
  filterx_env_freeze_object(&self->env, &self->object);
  return self;
}

/* A stash of an environment alone: there is no object to retrieve, what
 * gets frozen into its environment lives as long as the stash does. */
FilterXStashedObject *
filterx_stashed_env_new(void)
{
  FilterXStashedObject *self = g_new0(FilterXStashedObject, 1);
  g_atomic_counter_set(&self->ref_cnt, 1);

  filterx_env_init(&self->env);
  return self;
}

static GRWLock stash_rwl;

/* Keeps what @stash holds right now alive for as long as the current
 * FilterXEvalContext.  Returns it, NULL if the stash is empty. */
FilterXStashedObject *
filterx_stash_pin(FilterXStashedObject **stash)
{
  g_rw_lock_reader_lock(&stash_rwl);
  FilterXStashedObject *stashed_object = *stash;

  /* the evaluation takes a reference while the lock keeps it alive.  Once
   * the evaluation ends, it releases it, which in turn will release any
   * objects stored inside the stash. */
  if (stashed_object)
    filterx_eval_keep_stash_alive(stashed_object);
  g_rw_lock_reader_unlock(&stash_rwl);

  return stashed_object;
}

FilterXObject *
filterx_stash_retrieve(FilterXStashedObject **stash)
{
  FilterXStashedObject *stashed_object = filterx_stash_pin(stash);

  if (!stashed_object)
    return NULL;

  /* this filterx_object_ref() is normally a noop as the object itself is
   * frozen, but is here as a matter of correctness. */
  return filterx_object_ref(stashed_object->object);
}

/* NOTE: this consumes the `object` reference */
gboolean
filterx_stash_store(FilterXStashedObject **stash, FilterXObject *object, FilterXEnvironment *env)
{
  FilterXStashedObject *stashed_object = filterx_stashed_object_new(object, env);

  g_rw_lock_writer_lock(&stash_rwl);
  FilterXStashedObject *old_stashed_object = *stash;
  *stash = stashed_object;
  g_rw_lock_writer_unlock(&stash_rwl);

  filterx_stashed_object_unref(old_stashed_object);
  return TRUE;
}
