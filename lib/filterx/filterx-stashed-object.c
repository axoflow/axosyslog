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
 * A stashed object is a FilterXObject instance that multiple threads can
 * access (read-only!).  This mechanism is used by cached_json_file() to
 * keep loaded JSON representations around.
 *
 * The wrapped object is frozen into the environment of the stashed object
 * and is guaranteed to be alive as long as that environment is alive.
 * Whenever the object is to be changed (e.g.  JSON is reloaded), the
 * following happens:
 *
 *   - threads currently using the "old" copy keep the old environment
 *     alive (filterx_eval_keep_env_alive())
 *
 *   - a "new" FilterXStashedObject is created, and the stash variable is
 *     updated to the new value, the old one is freed.
 *
 *   - a new thread that ends up retrieving the stashed object will use the
 *     "new" copy.
 *
 *   - when all of the "old" using threads exit, the old environment is
 *     destroyed, destroying the old object as well.
 *
 * NOTE: this currently uses a mutex based update protocol, which could
 * generate contention on the mutex, as all worker threads will acquire the
 * mutex for the duration of the retrieval.
 */

/* It only pairs the object with the environment it is frozen into.  It is
 * owned by the stash, and a reader only touches it under the lock of the
 * stash: a store builds the new one before taking the lock and frees the old
 * one after releasing it. */
struct _FilterXStashedObject
{
  FilterXEnvironment *env;
  FilterXObject *object;
};

/* NOTE: consumes the `object` reference, takes one of its own to `env` */
static FilterXStashedObject *
filterx_stashed_object_new(FilterXObject *object, FilterXEnvironment *env)
{
  FilterXStashedObject *self = g_new0(FilterXStashedObject, 1);

  self->env = filterx_env_ref(env);
  self->object = object;
  filterx_env_freeze_object(self->env, &self->object);
  return self;
}

static void
filterx_stashed_object_free(FilterXStashedObject *self)
{
  if (!self)
    return;

  /* object does not need to be freed, as it was frozen, so will be freed
   * when the environment is freed */
  filterx_env_unref(self->env);
  g_free(self);
}

static GRWLock stash_rwl;

FilterXObject *
filterx_stash_retrieve(FilterXStashedObject **stash)
{
  FilterXObject *object = NULL;

  g_rw_lock_reader_lock(&stash_rwl);
  FilterXStashedObject *stashed_object = *stash;

  /* the evaluation takes a reference to the environment while the lock
   * keeps it alive.  Once the evaluation ends, it releases it, which in
   * turn will release any objects stored inside the stash. */
  if (stashed_object)
    {
      filterx_eval_keep_env_alive(stashed_object->env);

      /* this filterx_object_ref() is normally a noop as the object itself is
       * frozen, but is here as a matter of correctness. */
      object = filterx_object_ref(stashed_object->object);
    }
  g_rw_lock_reader_unlock(&stash_rwl);

  return object;
}

static void
_exchange(FilterXStashedObject **stash, FilterXStashedObject *stashed_object)
{
  g_rw_lock_writer_lock(&stash_rwl);
  FilterXStashedObject *old_stashed_object = *stash;
  *stash = stashed_object;
  g_rw_lock_writer_unlock(&stash_rwl);

  /* no reader touches it outside the lock */
  filterx_stashed_object_free(old_stashed_object);
}

/* NOTE: this consumes the `object` reference, @object gets frozen into @env.
 * The stash takes a reference of its own to @env. */
gboolean
filterx_stash_store(FilterXStashedObject **stash, FilterXObject *object, FilterXEnvironment *env)
{
  _exchange(stash, filterx_stashed_object_new(object, env));
  return TRUE;
}

void
filterx_stash_clear(FilterXStashedObject **stash)
{
  _exchange(stash, NULL);
}
