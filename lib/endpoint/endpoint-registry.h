/*
 * Copyright (c) 2026 Axoflow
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

#ifndef ENDPOINT_ENDPOINT_REGISTRY_H_INCLUDED
#define ENDPOINT_ENDPOINT_REGISTRY_H_INCLUDED

#include "endpoint/endpoint.h"
#include "persist-state.h"

/*
 * The process-wide table of destination endpoints, keyed by
 * "<transport>://<address>".  It lives outside of GlobalConfig, so the
 * endpoints (and their admin state) are shared by all drivers and survive
 * config reloads as long as somebody holds them.  An endpoint nobody holds
 * is freed, unless its admin state was overridden.
 *
 * acquire/release are meant for init/deinit time, they take a global lock.
 */

LogDestEndpoint *log_dest_endpoint_registry_acquire(const gchar *transport, const gchar *address);
LogDestEndpoint *log_dest_endpoint_registry_acquire_url(const gchar *url);
void log_dest_endpoint_registry_release(LogDestEndpoint *endpoint);

/* acquires an existing endpoint by its key, e.g. "tcp://10.0.0.1:514" */
LogDestEndpoint *log_dest_endpoint_registry_lookup(const gchar *key);

typedef void (*LogDestEndpointFunc)(LogDestEndpoint *endpoint, gpointer user_data);

/* in the order of their keys, @func runs with the registry locked */
void log_dest_endpoint_registry_foreach(LogDestEndpointFunc func, gpointer user_data);

/* admin overrides survive restarts through the persist file: save after
 * each change, restore at startup, before the drivers are initialized */
void log_dest_endpoint_registry_save_admin_state(PersistState *state, LogDestEndpoint *endpoint);
void log_dest_endpoint_registry_restore_admin_states(PersistState *state);

void log_dest_endpoint_registry_global_init(void);
void log_dest_endpoint_registry_global_deinit(void);

#endif
