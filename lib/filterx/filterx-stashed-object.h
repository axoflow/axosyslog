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

#ifndef FILTERX_STASHED_OBJECT_H_INCLUDED
#define FILTERX_STASHED_OBJECT_H_INCLUDED 1

#include "filterx/filterx-object.h"
#include "filterx/filterx-env.h"

/*
 * A stash is used to thread-safely exchange a FilterXObject instance under
 * a running configuration, e.g.  a JSON file cache_json_file() reloads.
 *
 * The object is frozen into an environment of its own, which keeps it
 * alive: a reader keeps the environment alive, not the object, as
 * FilterXObject itself does not have an atomic refcount.
 *
 * The encapsulated "object" is not locked in any way and may be accessed by
 * multiple threads, so it is "frozen", as otherwise its refcounts could
 * become corrupt.
 */
typedef struct _FilterXStashedObject FilterXStashedObject;

FilterXObject *filterx_stash_retrieve(FilterXStashedObject **stash);
/* consumes the @object reference, takes one of its own to @env */
gboolean filterx_stash_store(FilterXStashedObject **stash, FilterXObject *object, FilterXEnvironment *env);
void filterx_stash_clear(FilterXStashedObject **stash);

#endif
