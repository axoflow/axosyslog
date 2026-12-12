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

#include "geoip-parser.h"
#include "maxminddb-helper.h"

typedef struct _GeoIPParser GeoIPParser;

struct _GeoIPParser
{
  LogParser super;
  MMDB_s *database;

  gchar *database_path;
  gchar *kind;
  gchar *prefix;
};

void
geoip_parser_set_prefix(LogParser *s, const gchar *prefix)
{
  GeoIPParser *self = (GeoIPParser *) s;

  g_free(self->prefix);
  self->prefix = g_strdup(prefix);
}

void
geoip_parser_set_database_path(LogParser *s, const gchar *database_path)
{
  GeoIPParser *self = (GeoIPParser *) s;

  g_free(self->database_path);
  self->database_path = g_strdup(database_path);
}

void
geoip_parser_set_kind(LogParser *s, const gchar *kind)
{
  GeoIPParser *self = (GeoIPParser *) s;

  g_free(self->kind);
  self->kind = g_strdup(kind);
}

static gboolean
_mmdb_load_entry_data_list(GeoIPParser *self, const gchar *input, MMDB_entry_data_list_s **entry_data_list)
{
  int _gai_error, mmdb_error;
  MMDB_lookup_result_s result =
    MMDB_lookup_string(self->database, input, &_gai_error, &mmdb_error);

  if (!result.found_entry)
    {
      if (_gai_error != 0)
        msg_error("geoip2(): getaddrinfo failed",
                  evt_tag_str("gai_error", gai_strerror(_gai_error)),
                  evt_tag_str("ip", input),
                  log_pipe_location_tag(&self->super.super));

      if (mmdb_error != MMDB_SUCCESS )
        msg_error("geoip2(): maxminddb error",
                  evt_tag_str("error", MMDB_strerror(mmdb_error)),
                  evt_tag_str("ip", input),
                  log_pipe_location_tag(&self->super.super));

      return FALSE;
    }

  mmdb_error = MMDB_get_entry_data_list(&result.entry, entry_data_list);
  if (MMDB_SUCCESS != mmdb_error)
    {
      msg_debug("GeoIP2: MMDB_get_entry_data_list",
                evt_tag_str("error", MMDB_strerror(mmdb_error)));
      return FALSE;
    }
  return TRUE;
}

static gboolean
maxminddb_parser_process(LogParser *s, LogMessage **pmsg,
                         const LogPathOptions *path_options,
                         const gchar *input, gsize input_len)
{
  GeoIPParser *self = (GeoIPParser *) s;

  /* kind() found no database, leave the message untouched */
  if (!self->database)
    return TRUE;

  LogMessage *msg = log_msg_make_writable(pmsg, path_options);
  msg_trace("geoip2-parser message processing started",
            evt_tag_str("input", input),
            evt_tag_str("prefix", self->prefix),
            evt_tag_msg_reference(*pmsg));

  MMDB_entry_data_list_s *entry_data_list;
  if (!_mmdb_load_entry_data_list(self, input, &entry_data_list))
    return TRUE;

  GArray *path = g_array_new(TRUE, FALSE, sizeof(gchar *));
  g_array_append_val(path, self->prefix);

  gint status;
  dump_geodata_into_msg(msg, entry_data_list, path, &status);
  if (status != MMDB_SUCCESS)
    msg_error("geoip2(): failed to extract geodata",
              evt_tag_str("error", MMDB_strerror(status)),
              evt_tag_str("ip", input),
              log_pipe_location_tag(&self->super.super));

  MMDB_free_entry_data_list(entry_data_list);
  g_array_free(path, TRUE);

  return TRUE;
}

static LogPipe *
maxminddb_parser_clone(LogPipe *s)
{
  GeoIPParser *self = (GeoIPParser *) s;
  GeoIPParser *cloned;

  cloned = (GeoIPParser *) maxminddb_parser_new(s->cfg);
  log_parser_clone_settings(&self->super, &cloned->super);

  geoip_parser_set_database_path(&cloned->super, self->database_path);
  geoip_parser_set_kind(&cloned->super, self->kind);
  geoip_parser_set_prefix(&cloned->super, self->prefix);

  return &cloned->super.super;
}

static void
_close_database(GeoIPParser *self)
{
  if (self->database)
    {
      MMDB_close(self->database);
      g_free(self->database);
      self->database = NULL;
    }
}

static gboolean
maxminddb_parser_deinit(LogPipe *s)
{
  GeoIPParser *self = (GeoIPParser *) s;

  _close_database(self);
  return log_parser_deinit_method(s);
}

static void
maxminddb_parser_free(LogPipe *s)
{
  GeoIPParser *self = (GeoIPParser *) s;

  g_free(self->database_path);
  g_free(self->kind);
  g_free(self->prefix);
  _close_database(self);

  log_parser_free_method(s);
}

static void
remove_trailing_dot(gchar *str)
{
  if (!strlen(str))
    return;
  if (str[strlen(str)-1] == '.')
    str[strlen(str)-1] = 0;
}

static gboolean
_open_database(GeoIPParser *self)
{
  gchar *path = NULL;

  if (self->kind)
    {
      GError *error = NULL;
      if (!mmdb_resolve_database_kind(self->kind, &path, &error))
        {
          msg_error("geoip2(): error resolving database kind",
                    evt_tag_str("error", error->message),
                    log_pipe_location_tag(&self->super.super));
          g_error_free(error);
          return FALSE;
        }

      /* none of the databases of this kind are installed */
      if (!path)
        return TRUE;
    }
  else
    {
      path = self->database_path ? g_strdup(self->database_path) : mmdb_default_database();
      if (!path)
        return FALSE;
    }

  self->database = g_new0(MMDB_s, 1);
  if (!mmdb_open_database(path, self->database))
    {
      g_free(self->database);
      self->database = NULL;
      g_free(path);
      return FALSE;
    }

  g_free(path);
  return TRUE;
}

static gboolean
maxminddb_parser_init(LogPipe *s)
{
  GeoIPParser *self = (GeoIPParser *) s;

  if (!self->super.template_obj)
    {
      msg_error("geoip2(): template is a mandatory parameter", log_pipe_location_tag(s));
      return FALSE;
    }

  if (self->kind && self->database_path)
    {
      msg_error("geoip2(): kind() and database() are mutually exclusive", log_pipe_location_tag(s));
      return FALSE;
    }

  if (!_open_database(self))
    return FALSE;

  remove_trailing_dot(self->prefix);

  return log_parser_init_method(s);
}

LogParser *
maxminddb_parser_new(GlobalConfig *cfg)
{
  GeoIPParser *self = g_new0(GeoIPParser, 1);

  log_parser_init_instance(&self->super, cfg);
  self->super.super.init = maxminddb_parser_init;
  self->super.super.deinit = maxminddb_parser_deinit;
  self->super.super.free_fn = maxminddb_parser_free;
  self->super.super.clone = maxminddb_parser_clone;
  self->super.process = maxminddb_parser_process;

  geoip_parser_set_prefix(&self->super, ".geoip2");

  return &self->super;
}
