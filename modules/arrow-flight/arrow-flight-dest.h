/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Attila Szakacs <attila.szakacs@axoflow.com>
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

#ifndef ARROW_FLIGHT_DEST_H
#define ARROW_FLIGHT_DEST_H

#include "syslog-ng.h"

#include "compat/cpp-start.h"
#include "driver.h"
#include "template/templates.h"

typedef enum
{
  AFDRA_DISCONNECT,
  AFDRA_DROP,
  AFDRA_RETRY,
  AFDRA_SUCCESS,
} ArrowFlightDestResponseAction;

typedef enum
{
  AFDR_INVALID,
  AFDR_IO_ERROR,
  AFDR_CANCELLED,
  AFDR_UNKNOWN_ERROR,
  AFDR_KEY_ERROR,
  AFDR_ALREADY_EXISTS,
  AFDR_NOT_IMPLEMENTED,
} ArrowFlightDestResponse;

typedef struct _ArrowFlightDestDriver ArrowFlightDestDriver;

LogDriver *arrow_flight_dd_new(GlobalConfig *cfg);

void arrow_flight_dd_set_url(LogDriver *d, const gchar *url);
void arrow_flight_dd_set_path(LogDriver *d, LogTemplate *path);
void arrow_flight_dd_add_string_schema_field(LogDriver *d, const gchar *name, LogTemplate *value);
void arrow_flight_dd_add_integer_schema_field(LogDriver *d, const gchar *name, LogTemplate *value);
void arrow_flight_dd_add_double_schema_field(LogDriver *d, const gchar *name, LogTemplate *value);
void arrow_flight_dd_add_bool_schema_field(LogDriver *d, const gchar *name, LogTemplate *value);
void arrow_flight_dd_add_timestamp_schema_field(LogDriver *d, const gchar *name, LogTemplate *value);
void arrow_flight_dd_add_map_string_string_schema_field(LogDriver *d, const gchar *name, LogTemplate *value);
void arrow_flight_dd_set_batch_bytes(LogDriver *d, glong b);
void arrow_flight_dd_set_keepalive_time(LogDriver *d, gint t);
void arrow_flight_dd_set_keepalive_timeout(LogDriver *d, gint t);
void arrow_flight_dd_set_keepalive_max_pings(LogDriver *d, gint p);
void arrow_flight_dd_set_idle_reconnect_timeout(LogDriver *d, gint t);
void arrow_flight_dd_set_response_action(LogDriver *d, ArrowFlightDestResponse response,
                                         ArrowFlightDestResponseAction action);
void arrow_flight_dd_enable_tls(LogDriver *d);
void arrow_flight_dd_set_tls_ca_file(LogDriver *d, const gchar *path);
void arrow_flight_dd_set_tls_cert_file(LogDriver *d, const gchar *path);
void arrow_flight_dd_set_tls_key_file(LogDriver *d, const gchar *path);

LogTemplateOptions *arrow_flight_dd_get_template_options(LogDriver *d);

#include "compat/cpp-end.h"

#endif
