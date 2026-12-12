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

#ifndef MAXMINDDB_HELPER_H_INCLUDED
#define MAXMINDDB_HELPER_H_INCLUDED

#include <syslog-ng.h>
#include <maxminddb.h>
void append_mmdb_entry_data_to_gstring(GString *target, MMDB_entry_data_s *entry_data);
gchar *mmdb_default_database(void);
/* the map in sysconfdir is the user's customized copy of the shipped one */
#define MMDB_DATABASE_MAP_FILE SYSLOG_NG_PATH_SYSCONFDIR "/geoip-databases.tsv"
#define MMDB_SHIPPED_DATABASE_MAP_FILE "${pkgdatadir}/geoip-databases.tsv"
const gchar *mmdb_database_map_file(void);
#define MMDB_HELPER_ERROR mmdb_helper_error_quark()
GQuark mmdb_helper_error_quark(void);

gboolean mmdb_resolve_database_kind(const gchar *kind, gchar **path, GError **error);
gchar *mmdb_find_database_by_kind(const gchar *map_file, const gchar *kind, GPtrArray *candidates, GError **error);
gboolean mmdb_open_database(const gchar *path, MMDB_s *database);
/*
 * status is output-only: MMDB_SUCCESS on success, an MMDB error code on failure.
 * Returns the next unconsumed node; NULL can also mean successful end-of-list.
 */
MMDB_entry_data_list_s *dump_geodata_into_msg(LogMessage *msg,
                                              MMDB_entry_data_list_s *entry_data_list,
                                              GArray *path, gint *status);


#endif
