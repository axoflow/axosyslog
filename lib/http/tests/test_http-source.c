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
#include "socket/transport-mapper-inet.h"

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

Test(http_source, tls_options_without_transport_mean_https)
{
  TransportMapper *transport_mapper = http_transport_mapper_new();

  transport_mapper_inet_set_tls_context((TransportMapperInet *) transport_mapper,
                                        tls_context_new(TM_SERVER, "dummy-location"));
  cr_assert(transport_mapper_apply_transport(transport_mapper, configuration));
  cr_assert(eq(str, transport_mapper_get_transport(transport_mapper), "tls"));
  cr_assert(eq(int, transport_mapper_inet_get_server_port(transport_mapper), 443));

  transport_mapper_free(transport_mapper);
}

Test(http_source, no_tls_options_without_transport_mean_http)
{
  TransportMapper *transport_mapper = http_transport_mapper_new();

  cr_assert(transport_mapper_apply_transport(transport_mapper, configuration));
  cr_assert(eq(str, transport_mapper_get_transport(transport_mapper), "tcp"));

  transport_mapper_free(transport_mapper);
}

Test(http_source, tls_options_with_tcp_transport_are_rejected)
{
  TransportMapper *transport_mapper = http_transport_mapper_new();

  transport_mapper_set_transport(transport_mapper, "tcp");
  transport_mapper_inet_set_tls_context((TransportMapperInet *) transport_mapper,
                                        tls_context_new(TM_SERVER, "dummy-location"));
  cr_assert_not(transport_mapper_apply_transport(transport_mapper, configuration));

  transport_mapper_free(transport_mapper);
}

Test(http_source, unknown_transport_is_rejected)
{
  TransportMapper *transport_mapper = http_transport_mapper_new();

  transport_mapper_set_transport(transport_mapper, "foo");
  cr_assert_not(transport_mapper_apply_transport(transport_mapper, configuration));

  transport_mapper_free(transport_mapper);
}

Test(http_source, no_protocol_is_looked_up)
{
  TransportMapper *transport_mapper = http_transport_mapper_new();

  cr_assert(transport_mapper_apply_transport(transport_mapper, configuration));
  cr_assert_null(transport_mapper_get_logproto(transport_mapper));
  cr_assert_null(transport_mapper_get_server_proto_factory(transport_mapper));
  cr_assert(eq(int, transport_mapper_inet_get_server_port(transport_mapper), 80));

  transport_mapper_free(transport_mapper);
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
  configuration = NULL;
  app_shutdown();
}

TestSuite(http_source, .init = setup, .fini = teardown);
