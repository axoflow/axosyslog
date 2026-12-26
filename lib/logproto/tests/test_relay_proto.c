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
#include "libtest/mock-transport.h"
#include "libtest/proto_lib.h"
#include "libtest/grab-logging.h"
#include "libtest/persist_lib.h"

#include "logproto/logproto-relay-client.h"
#include "logproto/logproto-text-client.h"
#include "logproto/logproto-relay-server.h"
#include "logproto/relay-header.h"
#include "logproto/relay-stream.h"
#include "transport/transport-socket.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"
#include "stats/stats-cluster-key-builder.h"
#include "apphook.h"
#include "cfg.h"

#include <arpa/inet.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#define TEST_LOG_MSG_SIZE 4096

static PersistState *persist_state;
static GString *stream;
static RelaySequence sequence;
static LogTransportAuxData aux;

static LogMessage *
_create_msg(const gchar *source_ip, const gchar *cn)
{
  LogMessage *msg = log_msg_new_empty();

  log_msg_set_saddr_ref(msg, g_sockaddr_inet_new(source_ip, 5555));
  log_msg_set_daddr_ref(msg, g_sockaddr_inet_new("192.168.1.2", 514));
  if (cn)
    log_msg_set_value_by_name(msg, ".tls.x509_cn", cn, -1);
  return msg;
}

/* What the client is expected to send, appended to the stream the server
 * reads.  Only numbered if the test sets sequence. */
static void
_append_message(const gchar *source_ip, const gchar *cn, const gchar *payload, gsize payload_len)
{
  LogMessage *msg = _create_msg(source_ip, cn);
  guchar header[RELAY_HEADER_MAX_LEN];

  gsize header_len = relay_header_format(msg, payload_len, &sequence, header);
  sequence.number++;
  g_string_append_len(stream, (const gchar *) header, header_len);
  g_string_append_len(stream, payload, payload_len);
  log_msg_unref(msg);
}

static LogProtoServer *
_create_server(LogTransport *transport)
{
  LogProtoServer *proto = log_proto_relay_server_new(transport, get_inited_proto_server_options(), NULL);

  cr_assert(log_proto_server_validate_options(proto));
  return proto;
}

static LogProtoStatus
_fetch(LogProtoServer *proto, const guchar **msg, gsize *msg_len)
{
  Bookmark bookmark;
  LogProtoStatus status;

  /* a successful fetch without a message means that more data is needed */
  *msg = NULL;
  for (gint i = 0; i < 10000; i++)
    {
      gboolean may_read = TRUE;

      log_transport_aux_data_reinit(&aux);
      status = log_proto_server_fetch(proto, msg, msg_len, &may_read, &aux, &bookmark);
      if (status != LPS_SUCCESS || *msg)
        return status;
    }
  cr_assert_fail("no message after a lot of fetches");
  return LPS_ERROR;
}

static void
_append_value(NVHandle handle, const gchar *value, gsize value_len, gpointer user_data)
{
  g_string_append_printf((GString *) user_data, "%s=%s;", log_msg_get_value_name(handle, NULL), value);
}

/* @values is NULL if they are not to be checked */
static void
_assert_fetch(LogProtoServer *proto, const gchar *source_ip, const gchar *values,
              const gchar *payload, gsize payload_len)
{
  const guchar *msg;
  gsize msg_len;
  gchar buf[MAX_SOCKADDR_STRING];

  cr_assert_eq(_fetch(proto, &msg, &msg_len), LPS_SUCCESS);
  cr_assert_eq(msg_len, payload_len, "message length mismatch: %d, expected: %d", (gint) msg_len, (gint) payload_len);
  cr_assert_arr_eq(msg, payload, payload_len);

  cr_assert_not_null(aux.peer_addr);
  cr_assert_str_eq(g_sockaddr_format(aux.peer_addr, buf, sizeof(buf), GSA_ADDRESS_ONLY), source_ip);

  if (!values)
    return;

  GString *actual_values = g_string_new("");
  log_transport_aux_data_foreach(&aux, _append_value, actual_values);
  cr_assert_str_eq(actual_values->str, values);
  g_string_free(actual_values, TRUE);
}

static void
_assert_fetch_failure(LogProtoServer *proto, LogProtoStatus expected_status, const gchar *error)
{
  const guchar *msg;
  gsize msg_len;

  start_grabbing_messages();
  cr_assert_eq(_fetch(proto, &msg, &msg_len), expected_status);
  stop_grabbing_messages();
  cr_assert_null(aux.peer_addr);
  if (error)
    assert_grabbed_log_contains(error);
}

Test(relay_proto, client_sends_the_header_in_front_of_each_message)
{
  LogProtoClientOptionsStorage options;
  log_proto_client_options_defaults(&options.super);
  options.super.flush_lines = 2;

  LogTransport *transport = log_transport_mock_stream_new(NULL, 0);
  LogProtoClient *proto = log_proto_relay_client_new(transport, &options.super);

  const gchar *sources[] = { "10.0.0.1", "10.0.0.2" };
  const gchar *payloads[] = { "first", "second\nline" };
  for (gint i = 0; i < 2; i++)
    {
      LogMessage *msg = _create_msg(sources[i], NULL);
      gboolean consumed = FALSE;

      /* the header contains the time of receipt */
      msg->timestamps[LM_TS_RECVD].ut_sec = 1700000000;
      cr_assert_eq(log_proto_client_post(proto, msg, (const guchar *) payloads[i], strlen(payloads[i]), &consumed),
                   LPS_SUCCESS);
      cr_assert(consumed);
      log_msg_unref(msg);
    }
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);

  gchar sent[1024];
  gssize sent_len = log_transport_mock_read_from_write_buffer((LogTransportMock *) transport, sent, sizeof(sent));

  LogProtoServer *server = _create_server(log_transport_mock_records_new(sent, sent_len, LTM_EOF));
  _assert_fetch(server, "10.0.0.1", "", "first", 5);
  cr_assert_eq(aux.timestamp.tv_sec, 1700000000);
  _assert_fetch(server, "10.0.0.2", "", "second\nline", 11);
  _assert_fetch_failure(server, LPS_EOF, NULL);

  log_proto_server_free(server);
  log_proto_client_free(proto);
}

Test(relay_proto, metadata_belongs_to_the_message_it_arrived_with)
{
  _append_message("10.0.0.1", "client1", "foo", 3);
  _append_message("10.0.0.2", NULL, "bar\0\n<13>", 9);
  _append_message("10.0.0.3", "client3", "baz", 3);

  LogProtoServer *proto = _create_server(log_transport_mock_records_new(stream->str, stream->len, LTM_EOF));
  _assert_fetch(proto, "10.0.0.1", ".tls.x509_cn=client1;", "foo", 3);
  _assert_fetch(proto, "10.0.0.2", "", "bar\0\n<13>", 9);
  _assert_fetch(proto, "10.0.0.3", ".tls.x509_cn=client3;", "baz", 3);
  _assert_fetch_failure(proto, LPS_EOF, NULL);
  log_proto_server_free(proto);
}

/* the header and the message may arrive in different reads */
Test(relay_proto, messages_can_be_split_anywhere)
{
  _append_message("10.0.0.1", "client1", "foobar", 6);
  _append_message("10.0.0.2", "client2", "baz", 3);

  for (gsize split = 1; split < stream->len; split++)
    {
      LogProtoServer *proto = _create_server(
                                log_transport_mock_records_new(stream->str, split,
                                                               LTM_INJECT_ERROR(EAGAIN),
                                                               stream->str + split, stream->len - split,
                                                               LTM_EOF));
      _assert_fetch(proto, "10.0.0.1", ".tls.x509_cn=client1;", "foobar", 6);
      _assert_fetch(proto, "10.0.0.2", ".tls.x509_cn=client2;", "baz", 3);
      _assert_fetch_failure(proto, LPS_EOF, NULL);
      log_proto_server_free(proto);
    }
}

Test(relay_proto, messages_can_arrive_byte_by_byte)
{
  _append_message("10.0.0.1", "client1", "foobar", 6);
  _append_message("10.0.0.2", NULL, "baz", 3);

  /* the stream mock returns a single byte for each read */
  LogProtoServer *proto = _create_server(log_transport_mock_stream_new(stream->str, stream->len, LTM_EOF));
  _assert_fetch(proto, "10.0.0.1", ".tls.x509_cn=client1;", "foobar", 6);
  _assert_fetch(proto, "10.0.0.2", "", "baz", 3);
  _assert_fetch_failure(proto, LPS_EOF, NULL);
  log_proto_server_free(proto);
}

/* go around the buffer a few times, so that headers and messages end up at its end */
Test(relay_proto, stream_longer_than_the_buffer)
{
  gchar payload[700];
  gchar ip[32];

  for (gint i = 0; i < 100; i++)
    {
      memset(payload, 'a' + i % 26, sizeof(payload));
      g_snprintf(ip, sizeof(ip), "10.0.0.%d", i);
      _append_message(ip, "client", payload, 500 + i);
    }

  LogProtoServer *proto = _create_server(log_transport_mock_records_new(stream->str, stream->len, LTM_EOF));
  for (gint i = 0; i < 100; i++)
    {
      memset(payload, 'a' + i % 26, sizeof(payload));
      g_snprintf(ip, sizeof(ip), "10.0.0.%d", i);
      _assert_fetch(proto, ip, ".tls.x509_cn=client;", payload, 500 + i);
    }
  _assert_fetch_failure(proto, LPS_EOF, NULL);
  log_proto_server_free(proto);
}

/* log-msg-size() applies to the message, the header does not count */
Test(relay_proto, message_of_the_maximum_size)
{
  gchar payload[TEST_LOG_MSG_SIZE];

  memset(payload, 'x', sizeof(payload));
  _append_message("10.0.0.1", "client", payload, sizeof(payload));
  _append_message("10.0.0.2", NULL, "foo", 3);

  LogProtoServer *proto = _create_server(log_transport_mock_records_new(stream->str, stream->len, LTM_EOF));
  _assert_fetch(proto, "10.0.0.1", ".tls.x509_cn=client;", payload, sizeof(payload));
  _assert_fetch(proto, "10.0.0.2", "", "foo", 3);
  log_proto_server_free(proto);
}

Test(relay_proto, too_long_message_is_rejected)
{
  gchar payload[TEST_LOG_MSG_SIZE + 1];

  memset(payload, 'x', sizeof(payload));
  _append_message("10.0.0.1", NULL, payload, sizeof(payload));

  LogProtoServer *proto = _create_server(log_transport_mock_records_new(stream->str, stream->len, LTM_EOF));
  _assert_fetch_failure(proto, LPS_ERROR, "Incoming frame larger than log_msg_size()");
  log_proto_server_free(proto);
}

Test(relay_proto, too_long_message_is_trimmed)
{
  gchar payload[TEST_LOG_MSG_SIZE * 2 + 100];

  memset(payload, 'x', sizeof(payload));
  _append_message("10.0.0.1", "client", payload, sizeof(payload));
  _append_message("10.0.0.2", NULL, "foo", 3);

  proto_server_options.trim_large_messages = TRUE;
  LogProtoServer *proto = _create_server(log_transport_mock_records_new(stream->str, stream->len, LTM_EOF));
  _assert_fetch(proto, "10.0.0.1", ".tls.x509_cn=client;", payload, TEST_LOG_MSG_SIZE);
  _assert_fetch(proto, "10.0.0.2", "", "foo", 3);
  log_proto_server_free(proto);
}

static void
_append_numbered_messages(guint64 stream_id, guint64 first, guint64 last)
{
  sequence = (RelaySequence)
  {
    .stream_id = stream_id, .number = first
  };
  while (sequence.number <= last)
    _append_message("10.0.0.1", NULL, "foo", 3);
}

static void
_fetch_messages(LogProtoServer *proto, gint count)
{
  for (gint i = 0; i < count; i++)
    _assert_fetch(proto, "10.0.0.1", NULL, "foo", 3);
}

static StatsClusterKeyBuilder *
_create_stats_kb(void)
{
  StatsClusterKeyBuilder *kb = stats_cluster_key_builder_new();

  stats_cluster_key_builder_add_label(kb, stats_cluster_label("driver", "network"));
  return kb;
}

static void
_assert_lost_events(gint expected)
{
  StatsClusterKeyBuilder *kb = _create_stats_kb();
  stats_cluster_key_builder_set_name(kb, "input_lost_events_total");
  StatsClusterKey *key = stats_cluster_key_builder_build_single(kb);

  stats_lock();
  StatsCounterItem *counter = stats_get_counter(key, SC_TYPE_SINGLE_VALUE);
  stats_unlock();
  cr_assert_not_null(counter);
  cr_assert_eq(stats_counter_get(counter), expected, "unexpected number of lost events: %d, expected: %d",
               (gint) stats_counter_get(counter), expected);

  stats_cluster_key_free(key);
  stats_cluster_key_builder_free(kb);
}

/* receive a connection that breaks after @len bytes of the stream */
static void
_receive_connection(gsize len, gint expected_messages)
{
  StatsClusterKeyBuilder *kb = _create_stats_kb();
  LogProtoServer *proto = log_proto_relay_server_new(log_transport_mock_records_new(stream->str, len, LTM_EOF),
                                                     get_inited_proto_server_options(), kb);
  stats_cluster_key_builder_free(kb);
  const guchar *msg;
  gsize msg_len;

  _fetch_messages(proto, expected_messages);
  cr_assert_eq(_fetch(proto, &msg, &msg_len), LPS_EOF);
  log_proto_server_free(proto);
  g_string_truncate(stream, 0);
}

Test(relay_proto, messages_lost_with_a_connection_are_counted)
{
  _append_numbered_messages(1, 1, 3);
  _receive_connection(stream->len, 3);
  _assert_lost_events(0);

  _append_numbered_messages(1, 6, 6);
  _receive_connection(stream->len, 1);
  _assert_lost_events(2);

  _append_numbered_messages(1, 7, 8);
  _receive_connection(stream->len, 2);
  _assert_lost_events(2);
}

Test(relay_proto, messages_lost_from_multiple_streams)
{
  _append_numbered_messages(1, 1, 1);
  _append_numbered_messages(2, 1, 1);
  _receive_connection(stream->len, 2);
  _append_numbered_messages(1, 3, 3);
  _append_numbered_messages(2, 5, 5);
  _receive_connection(stream->len, 2);

  _assert_lost_events(1 + 3);
}

/* it depends on the sender if the last one is sent again */
Test(relay_proto, incomplete_message_does_not_count_as_received)
{
  _append_numbered_messages(1, 1, 3);
  _receive_connection(stream->len - 1, 2);
  _append_numbered_messages(1, 3, 4);
  _receive_connection(stream->len, 2);
  _assert_lost_events(0);

  _append_numbered_messages(1, 5, 6);
  _receive_connection(stream->len - 1, 1);
  _append_numbered_messages(1, 7, 7);
  _receive_connection(stream->len, 1);
  _assert_lost_events(1);
}

Test(relay_proto, messages_without_a_number_are_not_checked)
{
  _append_message("10.0.0.1", NULL, "foo", 3);
  _append_numbered_messages(1, 1, 2);
  sequence.stream_id = 0;
  _append_message("10.0.0.1", NULL, "foo", 3);
  _append_numbered_messages(1, 3, 3);
  _receive_connection(stream->len, 5);
  _assert_lost_events(0);
}

typedef LogProtoClient *(*ClientConstructor)(LogTransport *transport, const LogProtoClientOptions *options);

/* a new connection to 127.0.0.1:@port, that never sends anything there */
static LogProtoClient *
_connect(ClientConstructor construct, LogTransport **transport, const gchar *persist_name, gint port)
{
  static LogProtoClientOptionsStorage options;
  log_proto_client_options_defaults(&options.super);
  /* a datagram contains a single message */
  options.super.flush_lines = construct == log_proto_relay_dgram_client_new ? 1 : 100;

  *transport = log_transport_mock_records_new(NULL, 0);
  LogProtoClient *proto = construct(*transport, &options.super);

  struct sockaddr_in server = { .sin_family = AF_INET, .sin_port = htons(port) };
  inet_pton(AF_INET, "127.0.0.1", &server.sin_addr);
  gint fd = socket(AF_INET, SOCK_DGRAM, 0);
  cr_assert_eq(connect(fd, (struct sockaddr *) &server, sizeof(server)), 0);
  proto->transport_stack.fd = fd;

  cr_assert(log_proto_client_restart_with_state(proto, persist_state, persist_name));
  return proto;
}

static LogProtoClient *
_connect_client(LogTransport **transport, const gchar *persist_name, gint port)
{
  return _connect(log_proto_relay_client_new, transport, persist_name, port);
}

static LogProtoClient *
_connect_dgram_client(LogTransport **transport, const gchar *persist_name, gint port)
{
  return _connect(log_proto_relay_dgram_client_new, transport, persist_name, port);
}

/* the last one that was sent */
static RelaySequence received;

static void
_post_messages(LogProtoClient *proto, gint count)
{
  for (gint i = 0; i < count; i++)
    {
      LogMessage *msg = _create_msg("10.0.0.1", NULL);
      gboolean consumed = FALSE;

      cr_assert_eq(log_proto_client_post(proto, msg, (const guchar *) "foo", 3, &consumed), LPS_SUCCESS);
      cr_assert(consumed);
      log_msg_unref(msg);
    }
}

/* returns the ID of the stream */
static guint64
_assert_sent(LogTransport *transport, guint64 first, guint64 last)
{
  gchar sent[4096];
  gssize sent_len = log_transport_mock_read_from_write_buffer((LogTransportMock *) transport, sent, sizeof(sent));
  RelayAddressCache address_cache = {0};
  gsize header_len, pos = 0;
  guint32 message_len;

  for (guint64 expected = first; expected <= last; expected++)
    {
      cr_assert_eq(relay_header_parse((const guchar *) sent + pos, sent_len - pos, &address_cache, &aux, &received,
                                      &header_len, &message_len), RHPR_SUCCESS);
      cr_assert_neq(received.stream_id, 0);
      cr_assert_eq(received.number, expected, "unexpected number: %d, expected: %d",
                   (gint) received.number, (gint) expected);
      pos += header_len + message_len;
    }
  relay_address_cache_clear(&address_cache);
  return received.stream_id;
}

Test(relay_proto, client_continues_the_stream_on_the_next_connection)
{
  LogTransport *transport;

  LogProtoClient *proto = _connect_client(&transport, "d_node", 5514);
  _post_messages(proto, 3);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  guint64 stream_id = _assert_sent(transport, 1, 3);
  log_proto_client_free(proto);

  /* another server and another destination have streams of their own */
  proto = _connect_client(&transport, "d_node", 5515);
  _post_messages(proto, 1);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  cr_assert_neq(_assert_sent(transport, 1, 1), stream_id);
  log_proto_client_free(proto);

  proto = _connect_client(&transport, "d_other", 5514);
  _post_messages(proto, 1);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  cr_assert_neq(_assert_sent(transport, 1, 1), stream_id);
  log_proto_client_free(proto);

  proto = _connect_client(&transport, "d_node", 5514);
  _post_messages(proto, 2);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  cr_assert_eq(_assert_sent(transport, 4, 5), stream_id);
  log_proto_client_free(proto);
}

/* these are posted again to the next connection, so they must not leave a gap */
Test(relay_proto, messages_not_written_completely_keep_their_number)
{
  LogTransport *transport;

  LogProtoClient *proto = _connect_client(&transport, "d_node", 5514);
  _post_messages(proto, 1);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  _assert_sent(transport, 1, 1);

  /* one and a half of the three */
  gsize message_len = ((LogProtoTextClient *) proto)->batch.msg_lens[0];
  _post_messages(proto, 3);
  log_transport_mock_set_write_chunk_limit((LogTransportMock *) transport, message_len + message_len / 2);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  _assert_sent(transport, 2, 2);
  log_transport_mock_inject_write_error((LogTransportMock *) transport, EPIPE);
  cr_assert_eq(log_proto_client_flush(proto), LPS_ERROR);
  log_proto_client_free(proto);

  proto = _connect_client(&transport, "d_node", 5514);
  _post_messages(proto, 2);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  _assert_sent(transport, 3, 4);
  log_proto_client_free(proto);
}

static gint
_get_timeout(LogProtoClient *proto)
{
  GIOCondition cond, idle_cond;
  gint timeout = -1;

  cr_assert_not(log_proto_client_poll_prepare(proto, &cond, &idle_cond, &timeout));
  return timeout;
}

static void
_assert_heartbeat(LogTransport *transport, guint64 stream_id, guint64 next_number)
{
  guchar sent[4096];
  gssize sent_len = log_transport_mock_read_from_write_buffer((LogTransportMock *) transport, (gchar *) sent,
                                                              sizeof(sent));
  RelayAddressCache address_cache = {0};
  gsize header_len;
  guint32 message_len;

  cr_assert_eq(relay_header_parse(sent, sent_len, &address_cache, &aux, &received, &header_len, &message_len),
               RHPR_HEARTBEAT);
  cr_assert_eq(header_len, sent_len);
  cr_assert_eq(received.number, next_number);
  if (stream_id)
    cr_assert_eq(received.stream_id, stream_id);
}

Test(relay_proto, datagram_client_sends_heartbeats)
{
  LogTransport *transport;

  /* tests run at the same time, so each of them needs its own persist file */
  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_1.persist");
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);

  /* not even a message is needed for that */
  cr_assert(_get_timeout(proto) > 0);
  cr_assert(log_proto_client_handle_timeout(proto));
  _assert_heartbeat(transport, 0, 1);

  _post_messages(proto, 3);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  guint64 stream_id = _assert_sent(transport, 1, 3);
  for (gint i = 0; i < 2; i++)
    {
      cr_assert(log_proto_client_handle_timeout(proto));
      _assert_heartbeat(transport, stream_id, 4);
    }

  /* these don't have a number of their own */
  _post_messages(proto, 1);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  cr_assert_eq(_assert_sent(transport, 4, 4), stream_id);

  /* the connection is kept even if it does not work */
  log_transport_mock_inject_write_error((LogTransportMock *) transport, ECONNREFUSED);
  cr_assert(log_proto_client_handle_timeout(proto));
  log_proto_client_free(proto);
  commit_and_destroy_persist_state(persist_state);
}

/* the messages are flushed, returns the ID of the stream */
static guint64
_send_datagrams(LogProtoClient *proto, LogTransport *transport, guint64 first, guint64 last)
{
  _post_messages(proto, last - first + 1);
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  return _assert_sent(transport, first, last);
}

static void
_restart(void)
{
  relay_stream_global_deinit();
  persist_state = restart_persist_state(persist_state);
  relay_stream_global_init();
}

typedef struct _PersistFile
{
  gchar *contents;
  gsize len;
} PersistFile;

static PersistFile
_backup_persist_file(void)
{
  PersistFile file;

  persist_state_commit(persist_state);
  cr_assert(g_file_get_contents(persist_state_get_filename(persist_state), &file.contents, &file.len, NULL));
  return file;
}

/* start syslog-ng again with this file, @file is freed */
static void
_restart_with(PersistFile *file)
{
  gchar *filename = g_strdup(persist_state_get_filename(persist_state));

  relay_stream_global_deinit();
  persist_state_free(persist_state);
  cr_assert(g_file_set_contents(filename, file->contents, file->len, NULL));
  persist_state = create_persist_state_for_test(filename);
  relay_stream_global_init();
  g_free(file->contents);
  g_free(filename);
}

static void
_assert_continuation(guint64 previous_id, guint64 original_id, guint64 first_number)
{
  cr_assert_neq(received.stream_id, previous_id);
  cr_assert_eq(received.stream_id >> 32, previous_id >> 32);
  cr_assert_eq(received.previous_connection_id, (guint32) previous_id);
  cr_assert_eq(received.original_connection_id, (guint32) original_id);
  cr_assert_eq(received.first_number, first_number);
}

Test(relay_proto, datagram_client_continues_the_numbering_after_a_restart)
{
  LogTransport *transport;

  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_2.persist");
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);
  guint64 first_id = _send_datagrams(proto, transport, 1, 3);
  cr_assert_eq(received.previous_connection_id, 0);
  log_proto_client_free(proto);
  proto = _connect_dgram_client(&transport, "d_other", 5514);
  guint64 other_id = _send_datagrams(proto, transport, 1, 1);
  log_proto_client_free(proto);

  _restart();
  /* the numbering is not reset by a run that sends nothing */
  proto = _connect_dgram_client(&transport, "d_node", 5514);
  log_proto_client_free(proto);
  proto = _connect_dgram_client(&transport, "d_other", 5514);
  log_proto_client_free(proto);

  _restart();
  proto = _connect_dgram_client(&transport, "d_node", 5514);
  cr_assert(log_proto_client_handle_timeout(proto));
  _assert_heartbeat(transport, 0, 4);
  _assert_continuation(first_id, first_id, 4);
  guint64 second_id = _send_datagrams(proto, transport, 4, 5);
  _assert_continuation(first_id, first_id, 4);
  log_proto_client_free(proto);

  /* the stream is still the same on the next connection */
  proto = _connect_dgram_client(&transport, "d_node", 5514);
  cr_assert_eq(_send_datagrams(proto, transport, 6, 6), second_id);
  _assert_continuation(first_id, first_id, 4);
  log_proto_client_free(proto);
  proto = _connect_dgram_client(&transport, "d_other", 5514);
  _send_datagrams(proto, transport, 2, 2);
  _assert_continuation(other_id, other_id, 2);
  log_proto_client_free(proto);

  _restart();
  proto = _connect_dgram_client(&transport, "d_node", 5514);
  _send_datagrams(proto, transport, 7, 7);
  _assert_continuation(second_id, first_id, 7);
  log_proto_client_free(proto);
  commit_and_destroy_persist_state(persist_state);
}

Test(relay_proto, datagram_client_continues_the_numbering_after_a_crash)
{
  LogTransport *transport;

  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_3.persist");
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);
  guint64 stream_id = _send_datagrams(proto, transport, 1, 3);

  /* this is what the file contained before the connection was closed */
  PersistFile file = _backup_persist_file();
  log_proto_client_free(proto);
  _restart_with(&file);
  proto = _connect_dgram_client(&transport, "d_node", 5514);
  _send_datagrams(proto, transport, 4, 5);
  _assert_continuation(stream_id, stream_id, 4);
  log_proto_client_free(proto);
  commit_and_destroy_persist_state(persist_state);
}

/* what would be in the file if we were killed right after sending the last datagram */
static PersistFile file_at_last_write;

static gssize
_write_and_backup(LogTransport *s, const gpointer buf, gsize count)
{
  gssize rc = log_transport_mock_write_method(s, buf, count);

  if (rc > 0)
    file_at_last_write = _backup_persist_file();
  return rc;
}

static void
_assert_next_stream_continues_from(PersistFile *file, guint64 previous_id, guint64 first_number)
{
  LogTransport *transport;

  _restart_with(file);
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);
  cr_assert(log_proto_client_handle_timeout(proto));
  _assert_heartbeat(transport, 0, first_number);
  _assert_continuation(previous_id, previous_id, first_number);
  log_proto_client_free(proto);
}

/* otherwise the number would be used again, which would hide the loss of this datagram */
Test(relay_proto, datagram_client_is_killed_right_after_sending_a_datagram)
{
  LogTransport *transport;

  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_7.persist");
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);
  guint64 stream_id = _send_datagrams(proto, transport, 1, 2);
  transport->write = _write_and_backup;
  _send_datagrams(proto, transport, 3, 3);
  transport->write = log_transport_mock_write_method;
  log_proto_client_free(proto);

  _assert_next_stream_continues_from(&file_at_last_write, stream_id, 4);
  commit_and_destroy_persist_state(persist_state);
}

Test(relay_proto, datagram_client_is_killed_after_sending_a_delayed_datagram)
{
  LogTransport *transport;

  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_8.persist");
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);
  guint64 stream_id = _send_datagrams(proto, transport, 1, 2);

  /* the socket buffer is full */
  log_transport_mock_inject_write_error((LogTransportMock *) transport, EAGAIN);
  _post_messages(proto, 1);
  PersistFile file_before_write = _backup_persist_file();

  transport->write = _write_and_backup;
  cr_assert_eq(log_proto_client_flush(proto), LPS_SUCCESS);
  transport->write = log_transport_mock_write_method;
  _assert_sent(transport, 3, 3);
  log_proto_client_free(proto);

  _assert_next_stream_continues_from(&file_before_write, stream_id, 3);
  _assert_next_stream_continues_from(&file_at_last_write, stream_id, 4);
  commit_and_destroy_persist_state(persist_state);
}

/* or a power failure that prevented the last changes from being written to the disk */
Test(relay_proto, datagram_client_never_uses_a_stream_id_again_if_an_old_persist_file_is_restored)
{
  LogTransport *transport;

  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_4.persist");
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);
  guint64 first_id = _send_datagrams(proto, transport, 1, 3);
  log_proto_client_free(proto);

  PersistFile file = _backup_persist_file();
  _restart();
  proto = _connect_dgram_client(&transport, "d_node", 5514);
  guint64 second_id = _send_datagrams(proto, transport, 4, 10);
  log_proto_client_free(proto);

  _restart_with(&file);
  proto = _connect_dgram_client(&transport, "d_node", 5514);
  cr_assert_neq(_send_datagrams(proto, transport, 4, 5), second_id);
  _assert_continuation(first_id, first_id, 4);
  log_proto_client_free(proto);
  commit_and_destroy_persist_state(persist_state);
}

/* tells the receiver about the loss of the last messages */
Test(relay_proto, datagram_client_sends_a_heartbeat_when_closed)
{
  LogProtoClientOptionsStorage options;
  gint fds[2];
  guchar datagram[1024];
  RelayAddressCache address_cache = {0};
  gsize header_len;
  guint32 message_len;

  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_5.persist");
  log_proto_client_options_defaults(&options.super);
  options.super.flush_lines = 1;
  cr_assert_eq(socketpair(AF_UNIX, SOCK_DGRAM, 0, fds), 0);
  LogProtoClient *proto = log_proto_relay_dgram_client_new(log_transport_dgram_socket_new(fds[0]), &options.super);
  cr_assert(log_proto_client_restart_with_state(proto, persist_state, "d_node"));
  _post_messages(proto, 2);
  log_proto_client_free(proto);

  const RelayHeaderParseResult expected[] = { RHPR_SUCCESS, RHPR_SUCCESS, RHPR_HEARTBEAT };
  for (gint i = 0; i < G_N_ELEMENTS(expected); i++)
    {
      gssize len = recv(fds[1], datagram, sizeof(datagram), MSG_DONTWAIT);
      cr_assert_gt(len, 0);
      cr_assert_eq(relay_header_parse(datagram, len, &address_cache, &aux, &received, &header_len, &message_len),
                   expected[i]);
      cr_assert_eq(received.number, i + 1);
    }
  relay_address_cache_clear(&address_cache);
  close(fds[1]);
  commit_and_destroy_persist_state(persist_state);
}

/* the persist file is discarded in that case, before the connection is closed */
Test(relay_proto, datagram_client_can_be_closed_if_the_startup_fails)
{
  LogTransport *transport;

  persist_state = clean_and_create_persist_state_for_test("test_relay_proto_6.persist");
  LogProtoClient *proto = _connect_dgram_client(&transport, "d_node", 5514);
  _send_datagrams(proto, transport, 1, 3);
  persist_state_cancel(persist_state);
  log_proto_client_free(proto);
  persist_state_free(persist_state);
}

Test(relay_proto, no_heartbeat_without_datagrams)
{
  LogTransport *transport;
  LogProtoClient *proto = _connect_client(&transport, "d_node", 5514);

  cr_assert(_get_timeout(proto) <= 0);
  cr_assert_not(log_proto_client_handle_timeout(proto));
  log_proto_client_free(proto);
}

Test(relay_proto, other_protocols_are_rejected)
{
  const gchar *inputs[] = { "<13>1 - - - - - - foo\n", "21 <13>1 - - - - - - foo", "\xF5" "AX\x02" };

  for (gint i = 0; i < G_N_ELEMENTS(inputs); i++)
    {
      LogProtoServer *proto = _create_server(log_transport_mock_records_new(inputs[i], -1, LTM_EOF));
      _assert_fetch_failure(proto, LPS_ERROR, "Invalid frame header");
      log_proto_server_free(proto);
    }
}

Test(relay_proto, buffer_must_have_room_for_the_header)
{
  proto_server_options.max_msg_size = RELAY_HEADER_MAX_LEN - 1;

  LogProtoServer *proto = log_proto_relay_server_new(log_transport_mock_stream_new(LTM_EOF),
                                                     get_inited_proto_server_options(), NULL);
  start_grabbing_messages();
  cr_assert_not(log_proto_server_validate_options(proto));
  stop_grabbing_messages();
  assert_grabbed_log_contains("log-msg-size() is too small for transport(relay)");
  log_proto_server_free(proto);
}

Test(relay_proto, available_as_a_plugin)
{
  cr_assert_not_null(log_proto_client_get_factory(&configuration->plugin_context, "relay"));

  _append_message("10.0.0.1", NULL, "foo", 3);
  LogProtoServer *proto = construct_server_proto_plugin("relay",
                                                        log_transport_mock_records_new(stream->str, stream->len,
                                                          LTM_EOF));
  _assert_fetch(proto, "10.0.0.1", "", "foo", 3);
  log_proto_server_free(proto);
}

static void
setup(void)
{
  app_startup();
  init_proto_tests();
  proto_server_options.max_msg_size = TEST_LOG_MSG_SIZE;
  log_transport_aux_data_init(&aux);
  stream = g_string_new("");
  sequence = (RelaySequence)
  {
    0
  };
}

static void
teardown(void)
{
  g_string_free(stream, TRUE);
  log_transport_aux_data_destroy(&aux);
  deinit_proto_tests();
  app_shutdown();
}

TestSuite(relay_proto, .init = setup, .fini = teardown);
