/*
 * Copyright (c) 2026 Axoflow
 * Copyright (c) 2026 Attila Szakacs-Bertok <attila.szakacs@axoflow.com>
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

#include <criterion/criterion.h>
#include <criterion/new/assert.h>

#include "apphook.h"
#include "cfg.h"
#include "http/source/http-source.h"
#include "logmsg/logmsg.h"
#include "socket/transport-mapper-inet.h"

#include <string.h>

static void
assert_transport_name_is_http(TransportMapper *transport_mapper)
{
  gsize len;
  const gchar *transport_name;

  cr_assert(transport_mapper_apply_transport(transport_mapper, configuration));

  transport_name = transport_mapper_get_transport_name(transport_mapper, &len);
  cr_assert(eq(str, transport_name, "http"));
  cr_assert(eq(sz, len, strlen("http")));
}

Test(http_source, transport_name_of_a_plain_connection)
{
  TransportMapper *transport_mapper = http_transport_mapper_new();

  assert_transport_name_is_http(transport_mapper);

  transport_mapper_free(transport_mapper);
}

Test(http_source, transport_name_of_a_tls_connection)
{
  TransportMapper *transport_mapper = http_transport_mapper_new();

  transport_mapper_set_transport(transport_mapper, "tls");
  transport_mapper_inet_set_tls_context((TransportMapperInet *) transport_mapper,
                                        tls_context_new(TM_SERVER, "dummy-location"));

  assert_transport_name_is_http(transport_mapper);

  transport_mapper_free(transport_mapper);
}

static void
_assert_parsed_message(LogReaderOptions *reader_options, LogProtoServer *proto, const gchar *payload,
                       const gchar *expected_message)
{
  LogMessage *msg = http_sd_parse_message(reader_options, proto, (const guchar *) payload, strlen(payload));

  cr_assert_str_eq(log_msg_get_value(msg, LM_V_MESSAGE, NULL), expected_message);
  cr_assert_eq(log_msg_is_tag_by_id(msg, LM_T_MSG_TRUNCATED), strlen(expected_message) < strlen(payload));
  log_msg_unref(msg);
}

Test(http_source, log_msg_size_trims_the_message)
{
  LogReaderOptions reader_options = { 0 };
  log_reader_options_defaults(&reader_options);
  reader_options.proto_options.super.max_msg_size = 5;

  /* no-parse never calls the handler, but msg_format_parse() needs one */
  static MsgFormatHandler raw_format_handler;

  msg_format_options_process_flag(&reader_options.parse_options, "no-parse");
  msg_format_options_init(&reader_options.parse_options, configuration);
  reader_options.parse_options.format_handler = &raw_format_handler;

  StatsCounterItem truncated = {0};
  LogProtoServer proto = { .metrics.message_truncated = &truncated };

  _assert_parsed_message(&reader_options, &proto, "123", "123");
  _assert_parsed_message(&reader_options, &proto, "12345", "12345");
  cr_assert(eq(sz, stats_counter_get(&truncated), 0));
  _assert_parsed_message(&reader_options, &proto, "1234567890", "12345");
  cr_assert(eq(sz, stats_counter_get(&truncated), 1));

  log_reader_options_destroy(&reader_options);
}

Test(http_source, trimmed_length)
{
  LogProtoServerOptions proto_options = { .max_msg_size = -1 };

  cr_assert(eq(sz, http_sd_trimmed_length(&proto_options, 10), (gsize) 10));

  proto_options.max_msg_size = 5;
  cr_assert(eq(sz, http_sd_trimmed_length(&proto_options, 3), (gsize) 3));
  cr_assert(eq(sz, http_sd_trimmed_length(&proto_options, 5), (gsize) 5));
  cr_assert(eq(sz, http_sd_trimmed_length(&proto_options, 10), (gsize) 5));
}

static void
setup(void)
{
  app_startup();
  configuration = cfg_new_snippet();
}

static void
teardown(void)
{
  cfg_free(configuration);
  app_shutdown();
}

TestSuite(http_source, .init = setup, .fini = teardown);
