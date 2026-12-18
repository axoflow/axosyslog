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

#include "endpoint/endpoint-registry.h"
#include "messages.h"

#include <string.h>

static GMutex registry_lock;
static GHashTable *registry;

/* host names are case insensitive, file system paths (anything from the
 * first slash, e.g. "localhost.afunix:/run/socket") are not */
static gchar *
_normalize_address(const gchar *address)
{
  gsize host_len = strcspn(address, "/");
  gchar *normalized = g_strdup(address);

  for (gsize i = 0; i < host_len; i++)
    normalized[i] = g_ascii_tolower(normalized[i]);
  return normalized;
}

static gboolean
_has_port(const gchar *authority)
{
  const gchar *host_end = authority;

  if (authority[0] == '[')
    {
      host_end = strchr(authority, ']');
      if (!host_end)
        return FALSE;
    }
  return strchr(host_end, ':') != NULL;
}

static const gchar *
_default_port(const gchar *scheme)
{
  if (strcmp(scheme, "http") == 0)
    return "80";
  if (strcmp(scheme, "https") == 0)
    return "443";
  return NULL;
}

/* NOTE: runs with registry_lock held, takes ownership of @transport and @address */
static LogDestEndpoint *
_acquire(gchar *transport, gchar *address)
{
  gchar *key = g_strdup_printf("%s://%s", transport, address);

  LogDestEndpoint *endpoint = g_hash_table_lookup(registry, key);
  if (!endpoint)
    {
      endpoint = log_dest_endpoint_new(transport, address);
      g_hash_table_insert(registry, endpoint->key, endpoint);
    }
  endpoint->ref_cnt++;

  g_free(key);
  g_free(transport);
  g_free(address);
  return endpoint;
}

LogDestEndpoint *
log_dest_endpoint_registry_acquire(const gchar *transport, const gchar *address)
{
  g_assert(transport && transport[0] && address && address[0]);

  g_mutex_lock(&registry_lock);
  LogDestEndpoint *endpoint = _acquire(g_ascii_strdown(transport, -1), _normalize_address(address));
  g_mutex_unlock(&registry_lock);

  return endpoint;
}

/* The endpoint of a URL is its scheme and authority: the user info, path,
 * query and fragment are dropped, and the default port of http/https is
 * made explicit.  Returns NULL if @url has no scheme or host. */
LogDestEndpoint *
log_dest_endpoint_registry_acquire_url(const gchar *url)
{
  const gchar *scheme_end = strstr(url, "://");
  if (!scheme_end || scheme_end == url)
    return NULL;

  const gchar *authority = scheme_end + 3;
  gsize authority_len = strcspn(authority, "/?#");
  const gchar *userinfo_end = memchr(authority, '@', authority_len);
  if (userinfo_end)
    {
      authority_len -= userinfo_end + 1 - authority;
      authority = userinfo_end + 1;
    }
  if (authority_len == 0)
    return NULL;

  gchar *transport = g_ascii_strdown(url, scheme_end - url);
  gchar *address = g_ascii_strdown(authority, authority_len);

  const gchar *default_port = _default_port(transport);
  if (default_port && !_has_port(address))
    {
      gchar *address_with_port = g_strdup_printf("%s:%s", address, default_port);
      g_free(address);
      address = address_with_port;
    }

  g_mutex_lock(&registry_lock);
  LogDestEndpoint *endpoint = _acquire(transport, address);
  g_mutex_unlock(&registry_lock);

  return endpoint;
}

static gboolean
_split_key(const gchar *key, gchar **transport, gchar **address)
{
  const gchar *transport_end = strstr(key, "://");
  if (!transport_end || transport_end == key || !transport_end[3])
    return FALSE;

  *transport = g_ascii_strdown(key, transport_end - key);
  *address = _normalize_address(transport_end + 3);
  return TRUE;
}

LogDestEndpoint *
log_dest_endpoint_registry_lookup(const gchar *key)
{
  gchar *transport, *address;
  if (!_split_key(key, &transport, &address))
    return NULL;

  gchar *normalized_key = g_strdup_printf("%s://%s", transport, address);

  g_mutex_lock(&registry_lock);
  LogDestEndpoint *endpoint = g_hash_table_lookup(registry, normalized_key);
  if (endpoint)
    endpoint->ref_cnt++;
  g_mutex_unlock(&registry_lock);

  g_free(normalized_key);
  g_free(address);
  g_free(transport);
  return endpoint;
}

static gint
_compare_keys(gconstpointer a, gconstpointer b)
{
  const LogDestEndpoint *endpoint_a = *(const LogDestEndpoint **) a;
  const LogDestEndpoint *endpoint_b = *(const LogDestEndpoint **) b;

  return strcmp(endpoint_a->key, endpoint_b->key);
}

void
log_dest_endpoint_registry_foreach(LogDestEndpointFunc func, gpointer user_data)
{
  g_mutex_lock(&registry_lock);

  GPtrArray *endpoints = g_ptr_array_sized_new(g_hash_table_size(registry));
  GHashTableIter iter;
  gpointer value;
  g_hash_table_iter_init(&iter, registry);
  while (g_hash_table_iter_next(&iter, NULL, &value))
    g_ptr_array_add(endpoints, value);
  g_ptr_array_sort(endpoints, _compare_keys);

  for (guint i = 0; i < endpoints->len; i++)
    func(g_ptr_array_index(endpoints, i), user_data);

  g_mutex_unlock(&registry_lock);
  g_ptr_array_free(endpoints, TRUE);
}

/* an endpoint with an admin override is kept even if nobody holds it, so
 * the override applies when a driver acquires it again, e.g. after a
 * reload */
void
log_dest_endpoint_registry_release(LogDestEndpoint *endpoint)
{
  if (!endpoint)
    return;

  g_mutex_lock(&registry_lock);
  g_assert(endpoint->ref_cnt > 0);
  if (--endpoint->ref_cnt == 0 && log_dest_endpoint_get_admin_state(endpoint) == LDE_ADMIN_AUTO)
    g_hash_table_remove(registry, endpoint->key);
  g_mutex_unlock(&registry_lock);
}

/* persistence of admin overrides */

#define ADMIN_STATE_PERSIST_PREFIX "endpoint.admin_state("
#define ADMIN_STATE_PERSIST_SUFFIX ")"

typedef struct _PersistedAdminState
{
  guint32 admin_state;
} PersistedAdminState;

static gchar *
_format_admin_state_persist_name(const gchar *key)
{
  return g_strdup_printf(ADMIN_STATE_PERSIST_PREFIX "%s" ADMIN_STATE_PERSIST_SUFFIX, key);
}

static gchar *
_extract_key_from_admin_state_persist_name(const gchar *name)
{
  if (!g_str_has_prefix(name, ADMIN_STATE_PERSIST_PREFIX) || !g_str_has_suffix(name, ADMIN_STATE_PERSIST_SUFFIX))
    return NULL;

  gsize prefix_len = strlen(ADMIN_STATE_PERSIST_PREFIX);
  return g_strndup(name + prefix_len, strlen(name) - prefix_len - strlen(ADMIN_STATE_PERSIST_SUFFIX));
}

/* an endpoint following its observed state needs no entry */
void
log_dest_endpoint_registry_save_admin_state(PersistState *state, LogDestEndpoint *endpoint)
{
  gchar *persist_name = _format_admin_state_persist_name(log_dest_endpoint_get_key(endpoint));
  LogDestEndpointAdminState admin_state = log_dest_endpoint_get_admin_state(endpoint);

  if (admin_state == LDE_ADMIN_AUTO)
    {
      persist_state_remove_entry(state, persist_name);
      g_free(persist_name);
      return;
    }

  PersistEntryHandle handle = persist_state_alloc_entry(state, persist_name, sizeof(PersistedAdminState));
  if (handle)
    {
      PersistedAdminState *persisted = persist_state_map_entry(state, handle);
      persisted->admin_state = GUINT32_TO_BE(admin_state);
      persist_state_unmap_entry(state, handle);
    }
  else
    {
      msg_error("Error storing the admin state of a destination endpoint in the persist file",
                evt_tag_str("endpoint", log_dest_endpoint_get_key(endpoint)));
    }
  g_free(persist_name);
}

static void
_collect_admin_state_persist_names(gchar *name, gint entry_size, gpointer entry, gpointer user_data)
{
  GPtrArray *names = (GPtrArray *) user_data;

  if (g_str_has_prefix(name, ADMIN_STATE_PERSIST_PREFIX))
    g_ptr_array_add(names, g_strdup(name));
}

static gboolean
_load_admin_state(PersistState *state, const gchar *persist_name, LogDestEndpointAdminState *admin_state)
{
  gsize size;
  guint8 version;
  PersistEntryHandle handle = persist_state_lookup_entry(state, persist_name, &size, &version);

  if (!handle || size != sizeof(PersistedAdminState))
    return FALSE;

  PersistedAdminState *persisted = persist_state_map_entry(state, handle);
  guint32 value = GUINT32_FROM_BE(persisted->admin_state);
  persist_state_unmap_entry(state, handle);

  if (value != LDE_ADMIN_DISABLED && value != LDE_ADMIN_FORCED_UP)
    return FALSE;

  *admin_state = value;
  return TRUE;
}

static void
_restore_admin_state(PersistState *state, const gchar *persist_name)
{
  gchar *key = _extract_key_from_admin_state_persist_name(persist_name);
  gchar *transport, *address;
  LogDestEndpointAdminState admin_state;

  if (!key || !_load_admin_state(state, persist_name, &admin_state) || !_split_key(key, &transport, &address))
    {
      msg_warning("Dropping invalid destination endpoint admin state from the persist file",
                  evt_tag_str("persist_name", persist_name));
      persist_state_remove_entry(state, persist_name);
      g_free(key);
      return;
    }

  /* _acquire() takes over transport and address */
  g_mutex_lock(&registry_lock);
  LogDestEndpoint *endpoint = _acquire(transport, address);
  g_mutex_unlock(&registry_lock);

  log_dest_endpoint_set_admin_state(endpoint, admin_state);
  msg_notice("Restored the admin state of a destination endpoint",
             evt_tag_str("endpoint", log_dest_endpoint_get_key(endpoint)),
             evt_tag_str("admin", log_dest_endpoint_admin_state_to_str(admin_state)));

  /* kept by the registry due to the override */
  log_dest_endpoint_registry_release(endpoint);
  g_free(key);
}

void
log_dest_endpoint_registry_restore_admin_states(PersistState *state)
{
  GPtrArray *names = g_ptr_array_new_with_free_func(g_free);

  /* looking the entries up (instead of using the foreach data) also marks
   * them as in use, so they are kept for the next restart */
  persist_state_foreach_entry(state, _collect_admin_state_persist_names, names);
  for (guint i = 0; i < names->len; i++)
    _restore_admin_state(state, g_ptr_array_index(names, i));

  g_ptr_array_free(names, TRUE);
}

void
log_dest_endpoint_registry_global_init(void)
{
  registry = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify) log_dest_endpoint_free);
}

void
log_dest_endpoint_registry_global_deinit(void)
{
  g_hash_table_destroy(registry);
  registry = NULL;
}
