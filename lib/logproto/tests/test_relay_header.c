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

#include "logproto/relay-header.h"
#include "apphook.h"

#include <string.h>

static guchar header[RELAY_HEADER_MAX_LEN];
static LogTransportAuxData aux;
static RelayAddressCache address_cache;
static LogMessage *msg;
static RelaySequence sequence;

static void
_set_value(const gchar *name, const gchar *value)
{
  log_msg_set_value_by_name(msg, name, value, -1);
}

static void
_set_addresses(GSockAddr *saddr, GSockAddr *daddr)
{
  log_msg_set_saddr_ref(msg, saddr);
  log_msg_set_daddr_ref(msg, daddr);
}

static void
_set_recvd(gint64 sec, guint32 usec)
{
  msg->timestamps[LM_TS_RECVD].ut_sec = sec;
  msg->timestamps[LM_TS_RECVD].ut_usec = usec;
}

static gsize
_parse(gsize buf_len, RelayHeaderParseResult expected_result)
{
  gsize header_len = 0;
  guint32 message_len = 0;

  RelayHeaderParseResult result = relay_header_parse(header, buf_len, &address_cache, &aux, &sequence,
                                                     &header_len, &message_len);
  cr_assert_eq(result, expected_result, "unexpected parse result with %d bytes: %d, expected: %d",
               (gint) buf_len, result, expected_result);
  if (result == RHPR_SUCCESS)
    cr_assert_eq(message_len, 1234);
  return header_len;
}

static gsize
_format_and_parse(void)
{
  gsize header_len = relay_header_format(msg, 1234, &sequence, header);

  cr_assert_eq(_parse(header_len, RHPR_SUCCESS), header_len);
  return header_len;
}

static void
_assert_address(GSockAddr *addr, const gchar *expected)
{
  gchar buf[MAX_SOCKADDR_STRING];

  cr_assert_not_null(addr);
  cr_assert_str_eq(g_sockaddr_format(addr, buf, sizeof(buf), GSA_ADDRESS_PORT), expected);
}

static void
_append_value(NVHandle handle, const gchar *value, gsize value_len, gpointer user_data)
{
  g_string_append_printf((GString *) user_data, "%s=%s;", log_msg_get_value_name(handle, NULL), value);
}

static void
_assert_values(const gchar *expected)
{
  GString *values = g_string_new("");

  log_transport_aux_data_foreach(&aux, _append_value, values);
  cr_assert_str_eq(values->str, expected);
  g_string_free(values, TRUE);
}

Test(relay_header, heartbeat)
{
  static const guchar expected[] =
  {
    0xF5, 'A', 'X', 1,                                    /* magic and version */
    0, 44,                                                /* header length */
    0, 0,                                                 /* no address, no protocol */
    0, 0, 0, 0,                                           /* no message */
    0, 0, 0, 1,                                           /* flags */
  };
  static const guchar expected_tlv[] =
  {
    0, 6, 0, 16,                                          /* sequence */
    0xD4, 0xEB, 0x0F, 0x59, 0, 0, 0, 0x12,
    0, 0, 0, 0, 0, 0, 1, 0,
  };
  gint64 now = g_get_real_time();

  sequence = (RelaySequence)
  {
    .stream_id = G_GUINT64_CONSTANT(0xD4EB0F5900000012), .number = 256
  };
  gsize len = relay_header_format_heartbeat(&sequence, header);
  cr_assert_eq(len, 44);
  cr_assert_arr_eq(header, expected, sizeof(expected));
  cr_assert_arr_eq(header + 24, expected_tlv, sizeof(expected_tlv));

  sequence = (RelaySequence)
  {
    0
  };
  cr_assert_eq(_parse(len, RHPR_HEARTBEAT), len);
  cr_assert_eq(sequence.stream_id, G_GUINT64_CONSTANT(0xD4EB0F5900000012));
  cr_assert_eq(sequence.number, 256);
  gint64 sent = (gint64) aux.timestamp.tv_sec * G_USEC_PER_SEC + aux.timestamp.tv_nsec / 1000;
  cr_assert(sent >= now && sent <= g_get_real_time());

  for (gsize partial_len = 0; partial_len < len; partial_len++)
    _parse(partial_len, RHPR_NEED_MORE_DATA);
}

/* The bytes are pinned down, as they have to be understood by other versions */
Test(relay_header, wire_format)
{
  static const guchar expected[] =
  {
    0xF5, 'A', 'X', 1,
    0, 73,                                                /* header length */
    4, 17,                                                /* IPv4, UDP */
    0, 0, 0x04, 0xD2,                                     /* message length */
    0, 0, 0, 0,                                           /* flags */
    0x00, 0x06, 0x0A, 0x24, 0x18, 0x1E, 0x40, 0x07,       /* 1700000000.000007 */
    10, 0, 0, 1, 192, 168, 1, 2,
    0x15, 0xB3, 0x02, 0x02,                               /* ports: 5555, 514 */
    0, 6, 0, 16,                                          /* sequence */
    0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10,       /* host ID, connection ID */
    0, 0, 0, 1, 0, 0, 0, 2,                               /* number */
    0, 1, 0, 13, 'b', 's', 'd', 's', 'y', 's', 'l', 'o', 'g', '+', 'u', 'd', 'p',
  };

  _set_addresses(g_sockaddr_inet_new("10.0.0.1", 5555), g_sockaddr_inet_new("192.168.1.2", 514));
  _set_recvd(1700000000, 7);
  _set_value("TRANSPORT", "bsdsyslog+udp");
  msg->proto = IPPROTO_UDP;
  sequence.stream_id = G_GUINT64_CONSTANT(0xFEDCBA9876543210);
  sequence.number = G_GUINT64_CONSTANT(0x100000002);

  gsize header_len = relay_header_format(msg, 1234, &sequence, header);
  cr_assert_eq(header_len, sizeof(expected), "unexpected header length: %d", (gint) header_len);
  cr_assert_arr_eq(header, expected, sizeof(expected));
}

Test(relay_header, ipv4_metadata_is_retained)
{
  _set_addresses(g_sockaddr_inet_new("10.0.0.1", 5555), g_sockaddr_inet_new("192.168.1.2", 514));
  _set_recvd(1700000000, 123456);
  _set_value("TRANSPORT", "rfc5425");
  _set_value(".tls.x509_cn", "client");
  _set_value(".tls.x509_o", "Example");
  _set_value(".tls.x509_ou", "Unit");
  _set_value(".tls.x509_fp", "SHA1:AA:BB");
  msg->proto = IPPROTO_TCP;

  _format_and_parse();
  _assert_address(aux.peer_addr, "10.0.0.1:5555");
  _assert_address(aux.local_addr, "192.168.1.2:514");
  cr_assert_eq(aux.proto, IPPROTO_TCP);
  cr_assert_eq(aux.timestamp.tv_sec, 1700000000);
  cr_assert_eq(aux.timestamp.tv_nsec, 123456000);
  _assert_values("TRANSPORT=rfc5425;.tls.x509_cn=client;.tls.x509_o=Example;.tls.x509_ou=Unit;"
                 ".tls.x509_fp=SHA1:AA:BB;");
}

#if SYSLOG_NG_ENABLE_IPV6
Test(relay_header, ipv6_addresses_are_retained)
{
  _set_addresses(g_sockaddr_inet6_new("2001:db8::1", 5555), g_sockaddr_inet6_new("2001:db8::2", 514));

  _format_and_parse();
  _assert_address(aux.peer_addr, "[2001:db8::1]:5555");
  _assert_address(aux.local_addr, "[2001:db8::2]:514");

  /* IPv4 and IPv6 clients on the same connection, repeatedly */
  for (gint i = 0; i < 3; i++)
    {
      _set_addresses(g_sockaddr_inet_new("10.0.0.1", 5555), g_sockaddr_inet_new("192.168.1.2", 514));
      _format_and_parse();
      _assert_address(aux.peer_addr, "10.0.0.1:5555");
      _assert_address(aux.local_addr, "192.168.1.2:514");

      _set_addresses(g_sockaddr_inet6_new("2001:db8::1", 5555 + i), g_sockaddr_inet6_new("2001:db8::2", 514));
      _format_and_parse();
      _assert_address(aux.local_addr, "[2001:db8::2]:514");
      cr_assert_eq(g_sockaddr_get_port(aux.peer_addr), 5555 + i);
    }
}
#endif

/* only the port or only the address is different from the previous one */
Test(relay_header, addresses_are_right_with_interleaved_clients)
{
  gchar ip[32], expected[64];

  for (gint i = 0; i < 12; i++)
    {
      g_snprintf(ip, sizeof(ip), "10.0.0.%d", i / 2);
      g_snprintf(expected, sizeof(expected), "%s:%d", ip, 5555 + i % 2);

      _set_addresses(g_sockaddr_inet_new(ip, 5555 + i % 2), g_sockaddr_inet_new("192.168.1.2", 514 + i / 3));
      _format_and_parse();
      _assert_address(aux.peer_addr, expected);
      g_snprintf(expected, sizeof(expected), "192.168.1.2:%d", 514 + i / 3);
      _assert_address(aux.local_addr, expected);
    }
}

Test(relay_header, address_of_the_same_client_is_reused)
{
  _set_addresses(g_sockaddr_inet_new("10.0.0.1", 5555), g_sockaddr_inet_new("192.168.1.2", 514));
  _format_and_parse();

  GSockAddr *peer_addr = g_sockaddr_ref(aux.peer_addr);
  _format_and_parse();
  cr_assert_eq(aux.peer_addr, peer_addr);
  g_sockaddr_unref(peer_addr);
}

Test(relay_header, unknown_destination_is_all_zeroes)
{
  _set_addresses(g_sockaddr_inet_new("10.0.0.1", 5555), NULL);

  _format_and_parse();
  _assert_address(aux.peer_addr, "10.0.0.1:5555");
  _assert_address(aux.local_addr, "0.0.0.0:0");
}

Test(relay_header, non_ip_addresses_are_not_sent)
{
  _set_addresses(g_sockaddr_unix_new("/dev/log"), NULL);

  _format_and_parse();
  cr_assert_null(aux.peer_addr);
  cr_assert_null(aux.local_addr);
}

/* what was known about the hop must not be mistaken for the original client */
Test(relay_header, metadata_missing_from_the_header_clears_the_original)
{
  _set_addresses(NULL, NULL);
  _set_recvd(-1, 0);

  log_transport_aux_data_set_peer_addr_ref(&aux, g_sockaddr_inet_new("1.1.1.1", 1));
  log_transport_aux_data_set_local_addr_ref(&aux, g_sockaddr_inet_new("2.2.2.2", 2));
  log_transport_aux_data_add_nv_pair(&aux, log_msg_get_value_handle(".tls.x509_cn"), "relay", -1);
  aux.proto = IPPROTO_TCP;
  aux.timestamp.tv_sec = 1;

  _format_and_parse();
  cr_assert_null(aux.peer_addr);
  cr_assert_null(aux.local_addr);
  cr_assert_eq(aux.proto, 0);
  cr_assert_eq(aux.timestamp.tv_sec, 0);
  _assert_values("");
}

Test(relay_header, sequence_is_retained)
{
  _set_value("TRANSPORT", "rfc5425");
  sequence.stream_id = G_GUINT64_CONSTANT(0xFEDCBA9876543210);
  sequence.number = G_MAXUINT64 - 1;

  _format_and_parse();
  cr_assert_eq(sequence.stream_id, G_GUINT64_CONSTANT(0xFEDCBA9876543210));
  cr_assert_eq(sequence.number, G_MAXUINT64 - 1);
  _assert_values(".relay.stream_id=fedcba98@76543210;.relay.seqnum=18446744073709551614;TRANSPORT=rfc5425;");

  sequence = (RelaySequence)
  {
    .stream_id = 0x12, .number = 1
  };
  _format_and_parse();
  _assert_values(".relay.stream_id=00000000@00000012;.relay.seqnum=1;TRANSPORT=rfc5425;");
}

Test(relay_header, rcptid_is_retained)
{
  static const guchar expected_tlv[] =
  {
    0, 8, 0, 12,                                          /* rcptid */
    0xD4, 0xEB, 0x0F, 0x59,                               /* host ID */
    0, 0, 0, 1, 0, 0, 0, 2,                               /* rcptid */
  };

  msg->host_id = 0xD4EB0F59;
  msg->rcptid = G_GUINT64_CONSTANT(0x100000002);
  gsize header_len = _format_and_parse();
  cr_assert_eq(header_len, 24 + sizeof(expected_tlv));
  cr_assert_arr_eq(header + 24, expected_tlv, sizeof(expected_tlv));
  cr_assert_eq(aux.host_id, 0xD4EB0F59);
  cr_assert_eq(aux.rcptid, G_GUINT64_CONSTANT(0x100000002));

  /* the one in the previous header must not be used */
  msg->rcptid = 0;
  cr_assert_eq(_format_and_parse(), 24);
  cr_assert_eq(aux.rcptid, 0);
}

Test(relay_header, continuation_is_retained)
{
  static const guchar expected_tlv[] =
  {
    0, 7, 0, 16,                                          /* continuation */
    0x12, 0x34, 0x56, 0x78,                               /* the previous connection ID */
    0xFE, 0xDC, 0xBA, 0x98,                               /* the original connection ID */
    0, 0, 0, 1, 0, 0, 0, 2,                               /* first number */
  };

  sequence = (RelaySequence)
  {
    .stream_id = 1,
    .number = G_GUINT64_CONSTANT(0x100000003),
    .previous_connection_id = 0x12345678,
    .original_connection_id = 0xFEDCBA98,
    .first_number = G_GUINT64_CONSTANT(0x100000002),
  };
  gsize header_len = relay_header_format_heartbeat(&sequence, header);
  cr_assert_eq(header_len, 24 + 20 + sizeof(expected_tlv));
  cr_assert_arr_eq(header + header_len - sizeof(expected_tlv), expected_tlv, sizeof(expected_tlv));

  memset(&sequence, 0, sizeof(sequence));
  _parse(header_len, RHPR_HEARTBEAT);
  cr_assert_eq(sequence.number, G_GUINT64_CONSTANT(0x100000003));
  cr_assert_eq(sequence.previous_connection_id, 0x12345678);
  cr_assert_eq(sequence.original_connection_id, 0xFEDCBA98);
  cr_assert_eq(sequence.first_number, G_GUINT64_CONSTANT(0x100000002));

  /* not sent by the stream that starts the numbering */
  RelaySequence first_stream = { .stream_id = 1, .number = 3 };
  _parse(relay_header_format_heartbeat(&first_stream, header), RHPR_HEARTBEAT);
  cr_assert_eq(sequence.number, 3);
  cr_assert_eq(sequence.previous_connection_id, 0);
  cr_assert_eq(sequence.original_connection_id, 0);
  cr_assert_eq(sequence.first_number, 0);
}

Test(relay_header, sequence_is_optional)
{
  gsize header_len = relay_header_format(msg, 1234, &sequence, header);
  cr_assert_eq(header_len, 24);

  /* the one in the previous header must not be used */
  sequence.stream_id = 1;
  _parse(header_len, RHPR_SUCCESS);
  cr_assert_eq(sequence.stream_id, 0);
  _assert_values("");
}

Test(relay_header, values_that_do_not_fit_are_left_out)
{
  gchar long_value[RELAY_HEADER_MAX_LEN + 1];

  memset(long_value, 'x', sizeof(long_value) - 1);
  long_value[sizeof(long_value) - 1] = 0;
  _set_value("TRANSPORT", "rfc5425");
  _set_value(".tls.x509_cn", long_value);
  _set_value(".tls.x509_o", "Example");

  _format_and_parse();
  _assert_values("TRANSPORT=rfc5425;.tls.x509_o=Example;");
}

Test(relay_header, partial_header_needs_more_data)
{
  _set_addresses(g_sockaddr_inet_new("10.0.0.1", 5555), g_sockaddr_inet_new("192.168.1.2", 514));
  _set_value("TRANSPORT", "rfc5425");
  _set_value(".tls.x509_cn", "client");

  gsize header_len = relay_header_format(msg, 1234, &sequence, header);
  for (gsize len = 0; len < header_len; len++)
    _parse(len, RHPR_NEED_MORE_DATA);

  /* the message that follows is not touched */
  cr_assert_eq(_parse(header_len + 100, RHPR_SUCCESS), header_len);
}

Test(relay_header, invalid_magic_is_noticed_at_the_first_wrong_byte)
{
  relay_header_format(msg, 1234, &sequence, header);

  for (gsize i = 0; i < 4; i++)
    {
      header[i] ^= 0xFF;
      _parse(i, RHPR_NEED_MORE_DATA);
      _parse(i + 1, RHPR_INVALID);
      header[i] ^= 0xFF;
    }
}

static void
_set_header_len(guint16 len)
{
  header[4] = len >> 8;
  header[5] = len & 0xFF;
}

Test(relay_header, invalid_header_length)
{
  _set_addresses(g_sockaddr_inet_new("10.0.0.1", 5555), NULL);

  gsize header_len = relay_header_format(msg, 1234, &sequence, header);
  cr_assert_eq(header_len, 36);

  /* shorter than the fixed part, without room for the addresses, then for a TLV header */
  _set_header_len(23);
  _parse(sizeof(header), RHPR_INVALID);
  _set_header_len(35);
  _parse(sizeof(header), RHPR_INVALID);
  _set_header_len(38);
  _parse(sizeof(header), RHPR_INVALID);

  _set_header_len(RELAY_HEADER_MAX_LEN + 1);
  _parse(sizeof(header), RHPR_INVALID);
  cr_assert_null(aux.peer_addr);
}

Test(relay_header, invalid_address_family)
{
  relay_header_format(msg, 1234, &sequence, header);
  header[6] = 5;
  _parse(sizeof(header), RHPR_INVALID);
}

static gsize
_append_tlv(gsize header_len, guint16 type, guint16 declared_len, const gchar *value, gsize value_len)
{
  guchar tlv[] = { type >> 8, type & 0xFF, declared_len >> 8, declared_len & 0xFF };

  memcpy(&header[header_len], tlv, sizeof(tlv));
  memcpy(&header[header_len + sizeof(tlv)], value, value_len);
  header_len += sizeof(tlv) + value_len;
  _set_header_len(header_len);
  return header_len;
}

Test(relay_header, unknown_tlvs_and_flags_are_skipped)
{
  gsize header_len = relay_header_format(msg, 1234, &sequence, header);

  /* everything except the heartbeat */
  memset(&header[12], 0xFF, 3);
  header[15] = 0xFE;
  header_len = _append_tlv(header_len, 65000, 7, "unknown", 7);
  header_len = _append_tlv(header_len, 6, 7, "invalid", 7);
  header_len = _append_tlv(header_len, 2, 6, "client", 6);

  cr_assert_eq(_parse(header_len, RHPR_SUCCESS), header_len);
  _assert_values(".tls.x509_cn=client;");
  cr_assert_eq(sequence.stream_id, 0);
}

Test(relay_header, tlv_must_not_exceed_the_header)
{
  gsize header_len = relay_header_format(msg, 1234, &sequence, header);

  _append_tlv(header_len, 2, 7, "client", 6);
  _parse(sizeof(header), RHPR_INVALID);
  _assert_values("");
}

Test(relay_header, embedded_nul_must_not_add_name_value_pairs)
{
  gsize header_len = relay_header_format(msg, 1234, &sequence, header);

  header_len = _append_tlv(header_len, 2, 11, "a\0HOST\0evil", 11);
  _parse(header_len, RHPR_SUCCESS);
  _assert_values(".tls.x509_cn=a;");
}

static void
setup(void)
{
  app_startup();
  memset(header, 0, sizeof(header));
  log_transport_aux_data_init(&aux);
  msg = log_msg_new_empty();
}

static void
teardown(void)
{
  log_msg_unref(msg);
  log_transport_aux_data_destroy(&aux);
  relay_address_cache_clear(&address_cache);
  app_shutdown();
}

TestSuite(relay_header, .init = setup, .fini = teardown);
