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
#include <criterion/criterion.h>

#include "tests/loggen/relay_header_generator.c"

/* offsets within the header */
#define RECVD_USEC 16
#define ADDRESSES 24

static guchar header[256];

static void
_generate(int connection, int message_len, int expected_header_len)
{
  cr_assert_eq(get_relay_header_len(connection), expected_header_len, "unexpected header length: %d",
               get_relay_header_len(connection));
  generate_relay_header((char *) header, connection, message_len);
}

/* the same layout is expected by lib/logproto/tests/test_relay_header.c */
Test(loggen_relay_header, wire_format)
{
  static const guchar expected[] =
  {
    0xF5, 'A', 'X', 1,
    0, 53,                                                /* header length */
    4, 6,                                                 /* IPv4, TCP */
    0, 0, 0x04, 0xD2,                                     /* message length */
    0, 0, 0, 0,                                           /* flags */
    0, 0, 0, 0, 0, 0, 0, 0,                               /* time of receipt, checked separately */
    10, 0, 0, 1, 192, 168, 1, 2,
    0x15, 0xB3, 0x02, 0x59,                               /* ports: 5555, 601 */
    0, 1, 0, 13, 'b', 's', 'd', 's', 'y', 's', 'l', 'o', 'g', '+', 't', 'c', 'p',
  };
  guint64 recvd_usec;

  cr_assert(init_relay_headers(1, "bsdsyslog+tcp", "10.0.0.1", "5555", "192.168.1.2", "601"));
  gint64 before = g_get_real_time();
  _generate(0, 1234, sizeof(expected));
  gint64 after = g_get_real_time();

  memcpy(&recvd_usec, &header[RECVD_USEC], sizeof(recvd_usec));
  recvd_usec = GUINT64_FROM_BE(recvd_usec);
  cr_assert(before <= recvd_usec && recvd_usec <= after);

  memset(&header[RECVD_USEC], 0, sizeof(recvd_usec));
  cr_assert_arr_eq(header, expected, sizeof(expected));
}

Test(loggen_relay_header, ipv6_addresses)
{
  static const guchar expected[] =
  {
    0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    0xFD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    0x15, 0xB3, 0x02, 0x02,                               /* ports: 5555, 514 */
  };

  cr_assert(init_relay_headers(1, "bsdsyslog+tcp", "2001:db8::1", "5555", NULL, NULL));
  _generate(0, 1, 77);

  cr_assert_eq(header[6], 6);
  cr_assert_arr_eq(&header[ADDRESSES], expected, sizeof(expected));
}

Test(loggen_relay_header, connections_have_different_clients_by_default)
{
  static const guchar expected[][12] =
  {
    { 192, 168, 1, 1, 192, 168, 0, 1, 0x27, 0x10, 0x02, 0x02 },     /* ports: 10000, 514 */
    { 192, 168, 1, 2, 192, 168, 0, 1, 0x27, 0x11, 0x02, 0x02 },     /* ports: 10001, 514 */
  };

  cr_assert(init_relay_headers(2, "bsdsyslog+tcp", NULL, NULL, NULL, NULL));
  for (int i = 0; i < G_N_ELEMENTS(expected); i++)
    {
      _generate(i, 1, 53);
      cr_assert_arr_eq(&header[ADDRESSES], expected[i], sizeof(expected[i]));
    }
}

Test(loggen_relay_header, invalid_options_are_refused)
{
  cr_assert_not(init_relay_headers(1, "bsdsyslog+tcp", "localhost", NULL, NULL, NULL));
  cr_assert_not(init_relay_headers(1, "bsdsyslog+tcp", "10.0.0.1", NULL, "2001:db8::1", NULL));
  cr_assert_not(init_relay_headers(1, "bsdsyslog+tcp", NULL, "65536", NULL, NULL));
  cr_assert_not(init_relay_headers(1, "bsdsyslog+tcp", NULL, NULL, NULL, "syslog"));
  cr_assert_not(init_relay_headers(1, "bsdsyslog+tcp", NULL, "", NULL, NULL));
}

TestSuite(loggen_relay_header, .fini = free_relay_headers);
