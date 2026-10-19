/*
 * Copyright (c) 2017 Balabit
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

#include "maxminddb-helper.h"
#include "scratch-buffers.h"
#include "compat/inttypes.h"
#include <logmsg/logmsg.h>
#include <messages.h>
#include "reloc.h"

#include <string.h>
#include <glib/gstdio.h>
#include <unistd.h>

#define return_and_set_error_if(predicate, status)                     \
  if (predicate)                                                       \
    {                                                                  \
      *status = MMDB_INVALID_DATA_ERROR;                               \
      return NULL;                                                     \
    }

gchar *
mmdb_default_database(void)
{
  static const gchar *possible_paths[] =
  {
    "/usr/share/GeoIP/GeoLite2-City.mmdb", //centos, arch, fedora
    "/var/lib/GeoIP/GeoLite2-City.mmdb",   //ubuntu
  };

  for (gint i = 0; i <  G_N_ELEMENTS(possible_paths); ++i)
    {
      if (g_file_test(possible_paths[i], G_FILE_TEST_EXISTS))
        return g_strdup(possible_paths[i]);
    }

  return NULL;
}

const gchar *
mmdb_database_map_file(void)
{
  const gchar *map_file = get_installation_path_for(MMDB_DATABASE_MAP_FILE);

  if (g_file_test(map_file, G_FILE_TEST_EXISTS))
    return map_file;
  return get_installation_path_for(MMDB_SHIPPED_DATABASE_MAP_FILE);
}

static gboolean
_is_readable_file(const gchar *path)
{
  return g_file_test(path, G_FILE_TEST_IS_REGULAR) && g_access(path, R_OK) == 0;
}

/* Look up the database for @kind in @map_file, a file of "kind<TAB>path"
 * lines.  Returns the first readable path, or NULL if there is none, in
 * which case @candidates holds the paths that were tried (empty if @kind is
 * not listed at all).  @error is only set if @map_file cannot be read or
 * parsed. */
gchar *
mmdb_find_database_by_kind(const gchar *map_file, const gchar *kind, GPtrArray *candidates, GError **error)
{
  gchar *contents;

  if (!g_file_get_contents(map_file, &contents, NULL, error))
    return NULL;

  gchar *result = NULL;
  gchar **lines = g_strsplit(contents, "\n", -1);
  for (gint i = 0; lines[i] && !result; i++)
    {
      gchar *line = g_strstrip(lines[i]);
      if (line[0] == '\0' || line[0] == '#')
        continue;

      gchar **fields = g_strsplit_set(line, " \t", 2);
      gchar *path = fields[1] ? g_strstrip(fields[1]) : NULL;

      if (!path || !g_path_is_absolute(path))
        {
          g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                      "%s:%d: expected a kind and an absolute path separated by a tab", map_file, i + 1);
          g_strfreev(fields);
          break;
        }

      if (strcmp(fields[0], kind) == 0)
        {
          if (_is_readable_file(path))
            result = g_strdup(path);
          else
            g_ptr_array_add(candidates, g_strdup(path));
        }
      g_strfreev(fields);
    }

  g_strfreev(lines);
  g_free(contents);
  return result;
}

G_DEFINE_QUARK(mmdb-helper-error-quark, mmdb_helper_error)

/* Resolve @kind to a database path using the database map file.  A kind
 * that is listed but has none of its databases installed (or readable) is
 * not an error: databases may be installed after startup (e.g. downloaded
 * by an agent), so we warn and set @path to NULL, lookups then return no
 * data until a reload finds them. */
gboolean
mmdb_resolve_database_kind(const gchar *kind, gchar **path, GError **error)
{
  const gchar *map_file = mmdb_database_map_file();
  GPtrArray *candidates = g_ptr_array_new_with_free_func(g_free);
  GError *map_error = NULL;
  gboolean result = TRUE;

  *path = mmdb_find_database_by_kind(map_file, kind, candidates, &map_error);
  if (map_error)
    {
      g_set_error(error, MMDB_HELPER_ERROR, 0, "error reading the GeoIP database map: %s", map_error->message);
      g_error_free(map_error);
      result = FALSE;
    }
  else if (!*path && candidates->len == 0)
    {
      const gchar *custom_map_file = get_installation_path_for(MMDB_DATABASE_MAP_FILE);

      if (strcmp(map_file, custom_map_file) == 0)
        g_set_error(error, MMDB_HELPER_ERROR, 0, "unknown GeoIP database kind %s, add it to %s", kind, map_file);
      else
        g_set_error(error, MMDB_HELPER_ERROR, 0, "unknown GeoIP database kind %s, copy %s to %s and add it there",
                    kind, map_file, custom_map_file);
      result = FALSE;
    }
  else if (!*path)
    {
      g_ptr_array_add(candidates, NULL);
      gchar *tried = g_strjoinv(", ", (gchar **) candidates->pdata);
      msg_warning("No readable GeoIP database found, lookups return no data until one is installed "
                  "and the configuration is reloaded",
                  evt_tag_str("kind", kind),
                  evt_tag_str("map_file", map_file),
                  evt_tag_str("tried", tried));
      g_free(tried);
    }
  else
    {
      msg_debug("GeoIP database kind resolved",
                evt_tag_str("kind", kind),
                evt_tag_str("database", *path),
                evt_tag_str("map_file", map_file));
    }

  g_ptr_array_free(candidates, TRUE);
  return result;
}

gboolean
mmdb_open_database(const gchar *path, MMDB_s *database)
{
  int mmdb_status = MMDB_open(path, MMDB_MODE_MMAP, database);
  if (mmdb_status != MMDB_SUCCESS)
    {
      msg_error("Error opening GeoIP database",
                evt_tag_str("database", path),
                evt_tag_str("error", MMDB_strerror(mmdb_status)));
      return FALSE;
    }
  return TRUE;
}

void
append_mmdb_entry_data_to_gstring(GString *target, MMDB_entry_data_s *entry_data)
{

  switch (entry_data->type)
    {
    case MMDB_DATA_TYPE_UTF8_STRING:
      g_string_append_printf(target, "%.*s", entry_data->data_size, entry_data->utf8_string);
      break;
    case MMDB_DATA_TYPE_DOUBLE:
      g_string_append_printf(target, "%f", entry_data->double_value);
      break;
    case MMDB_DATA_TYPE_FLOAT:
      g_string_append_printf(target, "%f", (double)entry_data->float_value);
      break;
    case MMDB_DATA_TYPE_UINT16:
      g_string_append_printf(target, "%u", entry_data->uint16);
      break;
    case MMDB_DATA_TYPE_UINT32:
      g_string_append_printf(target, "%u", entry_data->uint32);
      break;
    case MMDB_DATA_TYPE_INT32:
      g_string_append_printf(target, "%d", entry_data->int32);
      break;
    case MMDB_DATA_TYPE_UINT64:
      g_string_append_printf(target, "%"G_GUINT64_FORMAT, entry_data->uint64);
      break;
    case MMDB_DATA_TYPE_BOOLEAN:
      g_string_append_printf(target, "%s", entry_data->boolean ? "true" : "false");
      break;
    case MMDB_DATA_TYPE_UINT128:
    case MMDB_DATA_TYPE_MAP:
    case MMDB_DATA_TYPE_BYTES:
    case MMDB_DATA_TYPE_ARRAY:
      g_assert_not_reached();
    default:
      g_assert_not_reached();
    }
}

static MMDB_entry_data_list_s *
mmdb_skip_tree(MMDB_entry_data_list_s *entry_data_list, gint *status);

static MMDB_entry_data_list_s *
mmdb_skip_map(MMDB_entry_data_list_s *entry_data_list, gint *status)
{
  guint32 size = entry_data_list->entry_data.data_size;

  for (entry_data_list = entry_data_list->next;
       size && entry_data_list; size--)
    {

      return_and_set_error_if(MMDB_DATA_TYPE_UTF8_STRING != entry_data_list->entry_data.type, status);

      entry_data_list = entry_data_list->next;
      entry_data_list = mmdb_skip_tree(entry_data_list, status);
      if (MMDB_SUCCESS != *status)
        {
          return NULL;
        }
    }

  *status = MMDB_SUCCESS;
  return entry_data_list;
}

static MMDB_entry_data_list_s *
mmdb_skip_array(MMDB_entry_data_list_s *entry_data_list, gint *status)
{
  uint32_t size = entry_data_list->entry_data.data_size;

  for (entry_data_list = entry_data_list->next;
       size && entry_data_list; size--)
    {
      entry_data_list = mmdb_skip_tree(entry_data_list, status);

      if (MMDB_SUCCESS != *status)
        {
          return NULL;
        }
    }
  *status = MMDB_SUCCESS;
  return entry_data_list;
}

static MMDB_entry_data_list_s *
mmdb_skip_tree(MMDB_entry_data_list_s *entry_data_list, gint *status)
{

  switch (entry_data_list->entry_data.type)
    {
    case MMDB_DATA_TYPE_MAP:
      return mmdb_skip_map(entry_data_list, status);
    case MMDB_DATA_TYPE_ARRAY:
      return mmdb_skip_array(entry_data_list, status);
    case MMDB_DATA_TYPE_BYTES:
    case MMDB_DATA_TYPE_BOOLEAN:
    case MMDB_DATA_TYPE_UINT128:
    case MMDB_DATA_TYPE_UTF8_STRING:
    case MMDB_DATA_TYPE_DOUBLE:
    case MMDB_DATA_TYPE_FLOAT:
    case MMDB_DATA_TYPE_UINT16:
    case MMDB_DATA_TYPE_UINT32:
    case MMDB_DATA_TYPE_UINT64:
    case MMDB_DATA_TYPE_INT32:
      entry_data_list = entry_data_list->next;
      break;

    default:
      *status = MMDB_INVALID_DATA_ERROR;
      return NULL;
    }

  *status = MMDB_SUCCESS;
  return entry_data_list;
}

static void
_geoip_log_msg_add_value(LogMessage *msg, GArray *path, GString *value)
{
  gchar *path_string = g_strjoinv(".", (gchar **)path->data);
  log_msg_set_value_by_name(msg, path_string, value->str, value->len);
  g_free(path_string);
}

static void
_print_preferred_string_for_lang(LogMessage *msg, MMDB_entry_data_s *entry_data, GArray *path,
                                 gchar *preferred_language)
{
  g_array_append_val(path, preferred_language);

  GString *value = scratch_buffers_alloc();
  g_string_printf(value, "%.*s",
                  entry_data->data_size,
                  entry_data->utf8_string);
  _geoip_log_msg_add_value(msg, path, value);
  g_array_remove_index(path, path->len-1);
}

static MMDB_entry_data_list_s *
check_language_and_maybe_insert(GString *key, gchar *preferred_language, LogMessage *msg,
                                MMDB_entry_data_list_s *entry_data_list, GArray *path, gint *status)
{
  if (!strcmp(key->str, preferred_language))
    {
      return_and_set_error_if(entry_data_list->entry_data.type != MMDB_DATA_TYPE_UTF8_STRING, status);

      _print_preferred_string_for_lang(msg, &entry_data_list->entry_data, path, preferred_language);
      entry_data_list = entry_data_list->next;
    }
  else
    {
      entry_data_list = mmdb_skip_tree(entry_data_list, status);
      if (MMDB_SUCCESS != *status)
        return NULL;
    }

  *status = MMDB_SUCCESS;
  return entry_data_list;
}

static MMDB_entry_data_list_s *
select_language(gchar *preferred_language, LogMessage *msg,
                MMDB_entry_data_list_s *entry_data_list, GArray *path, gint *status)
{

  return_and_set_error_if(entry_data_list->entry_data.type != MMDB_DATA_TYPE_MAP, status)

  guint32 size = entry_data_list->entry_data.data_size;

  for (entry_data_list = entry_data_list->next;
       size && entry_data_list; size--)
    {
      return_and_set_error_if(entry_data_list->entry_data.type != MMDB_DATA_TYPE_UTF8_STRING, status);

      GString *key = scratch_buffers_alloc();
      g_string_printf(key, "%.*s",
                      entry_data_list->entry_data.data_size,
                      entry_data_list->entry_data.utf8_string);

      entry_data_list = entry_data_list->next;
      entry_data_list = check_language_and_maybe_insert(key, preferred_language, msg,
                                                        entry_data_list, path, status);
      if (MMDB_SUCCESS != *status)
        return NULL;

    }
  *status = MMDB_SUCCESS;
  return entry_data_list;
}

static void
_index_array_in_path(GArray *path, guint32 _index, GString *indexer)
{
  g_string_printf(indexer, "%d", _index);
  ((gchar **)path->data)[path->len-1] = indexer->str;
}

MMDB_entry_data_list_s *
dump_geodata_into_msg_map(LogMessage *msg, MMDB_entry_data_list_s *entry_data_list, GArray *path, gint *status)
{
  guint32 size = entry_data_list->entry_data.data_size;

  for (entry_data_list = entry_data_list->next;
       size && entry_data_list; size--)
    {
      return_and_set_error_if(MMDB_DATA_TYPE_UTF8_STRING != entry_data_list->entry_data.type, status);

      GString *key = scratch_buffers_alloc();
      g_string_printf(key, "%.*s",
                      entry_data_list->entry_data.data_size,
                      entry_data_list->entry_data.utf8_string);

      g_array_append_val(path, key->str);
      entry_data_list = entry_data_list->next;

      if (!strcmp(key->str, "names"))
        entry_data_list = select_language("en", msg, entry_data_list, path, status);
      else
        entry_data_list = dump_geodata_into_msg(msg, entry_data_list, path, status);

      if (MMDB_SUCCESS != *status)
        return NULL;

      g_array_remove_index(path, path->len-1);
    }

  *status = MMDB_SUCCESS;
  return entry_data_list;
}

MMDB_entry_data_list_s *
dump_geodata_into_msg_array(LogMessage *msg, MMDB_entry_data_list_s *entry_data_list, GArray *path, gint *status)
{
  guint32 size = entry_data_list->entry_data.data_size;
  guint32 _index = 0;
  GString *indexer = scratch_buffers_alloc();
  g_array_append_val(path, indexer->str);

  for (entry_data_list = entry_data_list->next;
       (_index < size) && entry_data_list;
       _index++)
    {
      _index_array_in_path(path, _index, indexer);
      entry_data_list = dump_geodata_into_msg(msg, entry_data_list, path, status);

      if (MMDB_SUCCESS != *status)
        return NULL;
    }
  g_array_remove_index(path, path->len-1);

  *status = MMDB_SUCCESS;
  return entry_data_list;
}

static void G_GNUC_PRINTF(3, 4)
dump_geodata_into_msg_data(LogMessage *msg, GArray *path, gchar *fmt, ...)
{
  GString *value = scratch_buffers_alloc();
  va_list va;

  va_start(va, fmt);
  g_string_vprintf(value, fmt, va);
  va_end(va);

  _geoip_log_msg_add_value(msg, path, value);
}

MMDB_entry_data_list_s *
dump_geodata_into_msg(LogMessage *msg, MMDB_entry_data_list_s *entry_data_list, GArray *path, gint *status)
{
  switch (entry_data_list->entry_data.type)
    {
    case MMDB_DATA_TYPE_MAP:
      entry_data_list = dump_geodata_into_msg_map(msg, entry_data_list, path, status);
      if (MMDB_SUCCESS != *status)
        return NULL;
      break;

    case MMDB_DATA_TYPE_BYTES:
    case MMDB_DATA_TYPE_UINT128:
      g_assert_not_reached();

    case MMDB_DATA_TYPE_ARRAY:
      entry_data_list = dump_geodata_into_msg_array(msg, entry_data_list, path, status);
      if (MMDB_SUCCESS != *status)
        return NULL;
      break;
    case MMDB_DATA_TYPE_UTF8_STRING:
      dump_geodata_into_msg_data(msg, path, "%.*s", entry_data_list->entry_data.data_size,
                                 entry_data_list->entry_data.utf8_string);
      entry_data_list = entry_data_list->next;
      break;

    case MMDB_DATA_TYPE_DOUBLE:
      dump_geodata_into_msg_data(msg, path, "%f", entry_data_list->entry_data.double_value);
      entry_data_list = entry_data_list->next;
      break;

    case MMDB_DATA_TYPE_FLOAT:
      dump_geodata_into_msg_data(msg, path, "%f", (double)entry_data_list->entry_data.float_value);
      entry_data_list = entry_data_list->next;
      break;

    case MMDB_DATA_TYPE_UINT16:
      dump_geodata_into_msg_data(msg, path, "%u", entry_data_list->entry_data.uint16);
      entry_data_list = entry_data_list->next;
      break;

    case MMDB_DATA_TYPE_UINT32:
      dump_geodata_into_msg_data(msg, path, "%u", entry_data_list->entry_data.uint32);
      entry_data_list = entry_data_list->next;
      break;

    case MMDB_DATA_TYPE_UINT64:
      dump_geodata_into_msg_data(msg, path, "%" PRIu64, entry_data_list->entry_data.uint64);
      entry_data_list = entry_data_list->next;
      break;

    case MMDB_DATA_TYPE_INT32:
      dump_geodata_into_msg_data(msg, path, "%d", entry_data_list->entry_data.int32);
      entry_data_list = entry_data_list->next;
      break;
    case MMDB_DATA_TYPE_BOOLEAN:
      dump_geodata_into_msg_data(msg, path, "%s", entry_data_list->entry_data.boolean ? "true" : "false");
      entry_data_list = entry_data_list->next;
      break;
    default:
      *status = MMDB_INVALID_DATA_ERROR;
      return NULL;
    }

  *status = MMDB_SUCCESS;
  return entry_data_list;
}
