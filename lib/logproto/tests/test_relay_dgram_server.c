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
#include "libtest/proto_lib.h"
#include "libtest/grab-logging.h"
#include "libtest/persist_lib.h"
#include "libtest/fake-time.h"

#include "logproto/logproto-relay-dgram-server.h"
#include "logproto/logproto-client.h"
#include "logproto/relay-header.h"
#include "logproto/relay-stream.h"
#include "transport/transport-udp-socket.h"
#include "stats/stats-registry.h"
#include "stats/stats-cluster-single.h"
#include "stats/stats-cluster-key-builder.h"
#include "apphook.h"
#include "cfg.h"
#include "fdhelpers.h"
#include "gsocket.h"

#include <arpa/inet.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#define TEST_LOG_MSG_SIZE 4096

static struct sockaddr_in server_address;
static LogProtoServer *server;
static gint relay;
static LogTransportAuxData aux;

static gint
_create_socket(struct sockaddr_in *address)
{
  gint fd = socket(AF_INET, SOCK_DGRAM, 0);
  socklen_t len = sizeof(*address);

  *address = (struct sockaddr_in)
  {
    .sin_family = AF_INET
  };
  inet_pton(AF_INET, "127.0.0.1", &address->sin_addr);
  cr_assert_eq(bind(fd, (struct sockaddr *) address, sizeof(*address)), 0);
  cr_assert_eq(getsockname(fd, (struct sockaddr *) address, &len), 0);
  return fd;
}

/* returns a socket with a port of its own */
static gint
_create_relay(void)
{
  struct sockaddr_in address;
  gint fd = _create_socket(&address);

  cr_assert_eq(connect(fd, (struct sockaddr *) &server_address, sizeof(server_address)), 0);
  return fd;
}

static const gchar *driver_label = "network";

static StatsClusterKeyBuilder *
_create_stats_kb(void)
{
  StatsClusterKeyBuilder *kb = stats_cluster_key_builder_new();

  stats_cluster_key_builder_add_label(kb, stats_cluster_label("driver", driver_label));
  return kb;
}

static LogProtoServer *
_create_server(struct sockaddr_in *address)
{
  gint fd = _create_socket(address);
  g_fd_set_nonblock(fd, TRUE);

  StatsClusterKeyBuilder *kb = _create_stats_kb();
  LogProtoServer *proto = log_proto_relay_dgram_server_new(log_transport_udp_socket_new(fd),
                                                           get_inited_proto_server_options(), kb);
  stats_cluster_key_builder_free(kb);
  cr_assert(log_proto_server_validate_options(proto));
  return proto;
}

static void
_send_datagram(gint fd, gconstpointer data, gsize len)
{
  cr_assert_eq(send(fd, data, len, 0), len);
}

/* @source_ip is NULL if the message originates from the host of the relay */
static void
_send_message(gint fd, const gchar *source_ip, guint64 stream_id, guint64 number,
              const gchar *payload, gsize payload_len)
{
  guchar datagram[3 * RELAY_HEADER_MAX_LEN + TEST_LOG_MSG_SIZE];
  RelaySequence sequence = { .stream_id = stream_id, .number = number };
  LogMessage *msg = log_msg_new_empty();

  msg->host_id = 0xD4EB0F59;
  msg->rcptid = 0x100 + number;
  if (source_ip)
    {
      log_msg_set_saddr_ref(msg, g_sockaddr_inet_new(source_ip, 5555));
      log_msg_set_value_by_name(msg, "TRANSPORT", "original", -1);
    }

  gsize header_len = relay_header_format(msg, payload_len, &sequence, datagram);
  memcpy(datagram + header_len, payload, payload_len);
  _send_datagram(fd, datagram, header_len + payload_len);
  log_msg_unref(msg);
}

static void
_send_numbered(gint fd, guint64 stream_id, guint64 number)
{
  _send_message(fd, "10.0.0.1", stream_id, number, "foo", 3);
}

static LogProtoStatus
_fetch(const guchar **msg, gsize *msg_len)
{
  Bookmark bookmark;
  gboolean may_read = TRUE;

  *msg = NULL;
  log_transport_aux_data_reinit(&aux);
  return log_proto_server_fetch(server, msg, msg_len, &may_read, &aux, &bookmark);
}

/* sending to the loopback interface is asynchronous on some platforms */
static LogProtoStatus
_wait_and_fetch(const guchar **msg, gsize *msg_len)
{
  struct pollfd pfd = { .fd = log_proto_server_get_fd(server), .events = POLLIN };

  cr_assert_eq(poll(&pfd, 1, 10000), 1, "the datagram did not arrive");
  return _fetch(msg, msg_len);
}

static void
_assert_fetch(const gchar *source_ip, const gchar *payload, gsize payload_len)
{
  const guchar *msg;
  gsize msg_len;
  gchar buf[MAX_SOCKADDR_STRING];

  cr_assert_eq(_wait_and_fetch(&msg, &msg_len), LPS_SUCCESS);
  cr_assert_not_null(msg);
  cr_assert_eq(msg_len, payload_len, "message length mismatch: %d, expected: %d", (gint) msg_len, (gint) payload_len);
  cr_assert_arr_eq(msg, payload, payload_len);
  cr_assert_str_eq(g_sockaddr_format(aux.peer_addr, buf, sizeof(buf), GSA_ADDRESS_ONLY), source_ip);
}

static void
_assert_nothing_to_fetch(void)
{
  const guchar *msg;
  gsize msg_len;

  cr_assert_eq(_fetch(&msg, &msg_len), LPS_AGAIN);
  cr_assert_null(msg);
}

static void
_fetch_messages(gint count)
{
  for (gint i = 0; i < count; i++)
    _assert_fetch("10.0.0.1", "foo", 3);
  _assert_nothing_to_fetch();
}

static void
_append_value(NVHandle handle, const gchar *value, gsize value_len, gpointer user_data)
{
  g_string_append_printf((GString *) user_data, "%s=%s;", log_msg_get_value_name(handle, NULL), value);
}

/* the address of the relay is appended to @values */
static void
_assert_values(const gchar *values, gint from)
{
  GSockAddr *addr = g_socket_get_local_name(from);
  gchar *expected = g_strdup_printf("%sPEERIP=127.0.0.1;PEERPORT=%d;", values, g_sockaddr_get_port(addr));
  GString *actual = g_string_new("");

  log_transport_aux_data_foreach(&aux, _append_value, actual);
  cr_assert_str_eq(actual->str, expected);
  g_string_free(actual, TRUE);
  g_free(expected);
  g_sockaddr_unref(addr);
}

static gssize
_get_counter(const gchar *name, const gchar *label, const gchar *value)
{
  StatsClusterKeyBuilder *kb = _create_stats_kb();
  stats_cluster_key_builder_set_name(kb, name);
  stats_cluster_key_builder_add_label(kb, stats_cluster_label(label, value));
  StatsClusterKey *key = stats_cluster_key_builder_build_single(kb);

  stats_lock();
  StatsCounterItem *counter = stats_get_counter(key, SC_TYPE_SINGLE_VALUE);
  stats_unlock();
  cr_assert_not_null(counter, "%s is not registered", name);

  stats_cluster_key_free(key);
  stats_cluster_key_builder_free(kb);
  return stats_counter_get(counter);
}

static void
_assert_lost_events(gssize expected)
{
  gssize lost = _get_counter("input_lost_events_total", "peer_address", "127.0.0.1");

  cr_assert_eq(lost, expected, "unexpected number of lost events: %d, expected: %d", (gint) lost, (gint) expected);
}

/* The messages missing so far are not waited for any longer.  Needs two
 * messages on a stream that has nothing missing. */
static void
_let_time_pass(void)
{
  static guint64 number = 0;

  for (gint i = 0; i < 2; i++)
    {
      fake_time_add(RELAY_DATAGRAM_MAX_DELAY);
      _send_numbered(relay, 999, ++number);
      _fetch_messages(1);
    }
}

Test(relay_dgram_server, metadata_belongs_to_the_message_it_arrived_with)
{
  gint other_relay = _create_relay();

  _send_message(relay, "10.0.0.1", 1, 1, "foo", 3);
  _assert_fetch("10.0.0.1", "foo", 3);
  _assert_values(".relay.stream_id=00000000@00000001;.relay.seqnum=1;TRANSPORT=original;", relay);
  _send_message(other_relay, "10.0.0.2", 2, 1, "bar\0\n<13>", 9);
  _assert_fetch("10.0.0.2", "bar\0\n<13>", 9);
  _assert_values(".relay.stream_id=00000000@00000002;.relay.seqnum=1;TRANSPORT=original;", other_relay);
  _send_message(relay, NULL, 1, 2, "local", 5);
  _assert_fetch("127.0.0.1", "local", 5);
  _assert_values(".relay.stream_id=00000000@00000001;.relay.seqnum=2;", relay);
  _send_message(other_relay, "10.0.0.3", 0, 0, "unnumbered", 10);
  _assert_fetch("10.0.0.3", "unnumbered", 10);
  _assert_values("TRANSPORT=original;", other_relay);
  _send_message(relay, "10.0.0.4", 0, 0, "unnumbered", 10);
  _assert_fetch("10.0.0.4", "unnumbered", 10);
  _assert_values("TRANSPORT=original;", relay);
  _assert_nothing_to_fetch();
  close(other_relay);
}

/* a relay gets a new port when it reconnects */
Test(relay_dgram_server, stream_may_continue_from_another_port)
{
  gint reconnected_relay = _create_relay();

  _send_numbered(relay, 1, 1);
  _assert_fetch("10.0.0.1", "foo", 3);
  _assert_values(".relay.stream_id=00000000@00000001;.relay.seqnum=1;TRANSPORT=original;", relay);
  _send_numbered(reconnected_relay, 1, 3);
  _assert_fetch("10.0.0.1", "foo", 3);
  _assert_values(".relay.stream_id=00000000@00000001;.relay.seqnum=3;TRANSPORT=original;", reconnected_relay);

  _let_time_pass();
  _assert_lost_events(1);
  close(reconnected_relay);
}

/* sent by anything else than transport(relay-udp), or damaged */
Test(relay_dgram_server, invalid_datagrams_are_dropped)
{
  RelaySequence sequence = { 0 };
  LogMessage *logmsg = log_msg_new_empty();
  guchar datagram[RELAY_HEADER_MAX_LEN + 3];
  gsize header_len = relay_header_format(logmsg, 3, &sequence, datagram);
  const guchar *msg;
  gsize msg_len;

  memcpy(datagram + header_len, "foo", 3);
  _send_datagram(relay, "<13>Dec 24 12:00:00 host app: foo", 33);
  _send_datagram(relay, datagram, header_len - 1);
  /* longer than what the header says */
  datagram[11] = 2;
  _send_datagram(relay, datagram, header_len + 3);
  _send_message(relay, "10.0.0.1", 0, 0, "valid", 5);

  start_grabbing_messages();
  for (gint i = 0; i < 3; i++)
    {
      cr_assert_eq(_wait_and_fetch(&msg, &msg_len), LPS_SUCCESS);
      cr_assert_null(msg);
    }
  stop_grabbing_messages();
  assert_grabbed_log_contains("Dropping a datagram without a valid header");
  cr_assert_eq(_get_counter("input_transport_errors_total", "reason", "invalid-frame-header"), 3);

  _assert_fetch("10.0.0.1", "valid", 5);
  _assert_nothing_to_fetch();
  log_msg_unref(logmsg);
}

/* log-msg-size() applies to the message, the header does not count */
Test(relay_dgram_server, message_longer_than_log_msg_size_is_truncated)
{
  gchar payload[TEST_LOG_MSG_SIZE + 2 * RELAY_HEADER_MAX_LEN];
  const guchar *msg;
  gsize msg_len;

  memset(payload, 'x', sizeof(payload));
  _send_message(relay, "10.0.0.1", 1, 1, payload, TEST_LOG_MSG_SIZE);
  _send_message(relay, "10.0.0.1", 1, 2, payload, sizeof(payload));
  _send_message(relay, "10.0.0.1", 1, 3, "", 0);
  _send_message(relay, "10.0.0.1", 1, 4, "foo", 3);

  _assert_fetch("10.0.0.1", payload, TEST_LOG_MSG_SIZE);
  cr_assert_eq(_wait_and_fetch(&msg, &msg_len), LPS_SUCCESS);
  cr_assert(msg_len >= TEST_LOG_MSG_SIZE && msg_len < TEST_LOG_MSG_SIZE + RELAY_HEADER_MAX_LEN);
  _assert_fetch("10.0.0.1", "", 0);
  _assert_fetch("10.0.0.1", "foo", 3);

  _let_time_pass();
  _assert_lost_events(0);
}

Test(relay_dgram_server, lost_messages_are_counted)
{
  gint other_relay = _create_relay();

  /* 3 and 4 are lost, the rest is reordered */
  const guint64 numbers[] = { 1, 5, 2, 7, 6 };
  for (gint i = 0; i < G_N_ELEMENTS(numbers); i++)
    {
      _send_numbered(relay, 1, numbers[i]);
      _send_numbered(other_relay, 2, i + 1);
    }
  _fetch_messages(2 * G_N_ELEMENTS(numbers));
  _assert_lost_events(0);
  _let_time_pass();
  _assert_lost_events(2);

  _send_numbered(relay, 1, 8);
  _send_numbered(other_relay, 2, 7);
  _fetch_messages(2);
  _let_time_pass();
  _assert_lost_events(3);
  close(other_relay);
}

static gint
_count_grabbed(const gchar *pattern)
{
  GString *messages = g_string_new("");
  gint count = 0;

  format_grabbed_messages(messages);
  for (const gchar *pos = messages->str; (pos = strstr(pos, pattern)); pos++)
    count++;
  g_string_free(messages, TRUE);
  return count;
}

Test(relay_dgram_server, lost_messages_are_logged)
{
  start_grabbing_messages();
  _send_numbered(relay, G_GUINT64_CONSTANT(0xD4EB0F5900000012), 1);
  _send_numbered(relay, G_GUINT64_CONSTANT(0xD4EB0F5900000012), 5);
  _fetch_messages(2);
  _let_time_pass();
  stop_grabbing_messages();

  assert_grabbed_log_contains("Messages of another syslog-ng were lost on their way to transport(relay-udp); "
                              "peer_address='127.0.0.1', host_id='d4eb0f59', connection_id='00000012', "
                              "lost='3', first='2', last='4', "
                              "received_after='2023-11-14T22:13:20.123000+00:00', "
                              "received_before='2023-11-14T22:13:20.123000+00:00', "
                              "previous_uniqid='d4eb0f59@0000000000000101', "
                              "next_uniqid='d4eb0f59@0000000000000105'");
}

/* the number of log messages does not depend on the number of lost ones */
Test(relay_dgram_server, loss_is_not_logged_all_the_time)
{
  const gint count = RELAY_DATAGRAM_WINDOW + 1000;

  start_grabbing_messages();
  for (guint64 number = 1; number < count; number += 2)
    {
      _send_numbered(relay, 1, number);
      _fetch_messages(1);
    }
  _let_time_pass();
  _let_time_pass();
  stop_grabbing_messages();

  _assert_lost_events(count / 2 - 1);
  cr_assert(_count_grabbed("were lost on their way") <= 2);
}

/* streams have to be replaced in the cache all the time */
Test(relay_dgram_server, more_streams_than_the_size_of_the_cache)
{
  for (guint64 number = 1; number <= 3; number++)
    {
      for (guint64 stream_id = 1; stream_id <= 1000; stream_id++)
        {
          _send_numbered(relay, stream_id, number);
          _fetch_messages(1);
        }
    }

  /* one message is lost from one of them */
  _send_numbered(relay, 500, 5);
  _fetch_messages(1);
  _let_time_pass();
  _assert_lost_events(1);
}

/* with so-reuseport() and ebpf(reuseport()) */
Test(relay_dgram_server, stream_distributed_among_sockets)
{
  LogProtoServer *first_server = server;
  gint first_relay = relay;
  LogProtoServer *second_server = _create_server(&server_address);
  gint second_relay = _create_relay();

  for (guint64 number = 1; number <= 100; number++)
    {
      gboolean is_second = number % 3 == 0;

      if (number == 50)
        continue;
      server = is_second ? second_server : first_server;
      _send_numbered(is_second ? second_relay : first_relay, 1, number);
      _fetch_messages(1);
    }
  server = first_server;
  _let_time_pass();
  _assert_lost_events(1);

  log_proto_server_free(second_server);
  close(second_relay);
}

static void
_send_and_fetch_heartbeat(guint64 stream_id, guint64 next_number)
{
  RelaySequence next = { .stream_id = stream_id, .number = next_number };
  guchar heartbeat[RELAY_HEADER_MAX_LEN];
  const guchar *msg;
  gsize msg_len;

  _send_datagram(relay, heartbeat, relay_header_format_heartbeat(&next, heartbeat));
  cr_assert_eq(_wait_and_fetch(&msg, &msg_len), LPS_SUCCESS);
  cr_assert_null(msg);
}

Test(relay_dgram_server, heartbeats_are_enough_to_notice_a_loss)
{
  _send_numbered(relay, 1, 1);
  _fetch_messages(1);
  for (gint i = 0; i < 2; i++)
    {
      _assert_lost_events(0);
      fake_time_add(RELAY_DATAGRAM_MAX_DELAY);
      _send_and_fetch_heartbeat(1, 5);
    }
  _assert_lost_events(3);
  cr_assert_eq(_get_counter("input_transport_errors_total", "reason", "invalid-frame-header"), 0);

  /* does not belong to any of the streams */
  start_grabbing_messages();
  _send_and_fetch_heartbeat(0, 5);
  stop_grabbing_messages();
  cr_assert_eq(_get_counter("input_transport_errors_total", "reason", "invalid-frame-header"), 1);
}

static gint
_get_timeout(void)
{
  GIOCondition cond;
  gint timeout = -1;

  cr_assert_eq(log_proto_server_poll_prepare(server, &cond, &timeout), LPPA_POLL_IO);
  return timeout;
}

Test(relay_dgram_server, loss_is_noticed_even_if_nothing_is_received_afterwards)
{
  cr_assert(_get_timeout() <= 0);
  _send_numbered(relay, 1, 1);
  _send_numbered(relay, 1, 4);
  _fetch_messages(2);

  start_grabbing_messages();
  for (gint i = 0; _get_timeout() > 0; i++)
    {
      cr_assert_lt(i, 3, "still waiting for the missing messages");
      fake_time_add(_get_timeout());
      cr_assert(log_proto_server_handle_timeout(server));
    }
  stop_grabbing_messages();
  _assert_lost_events(2);
  assert_grabbed_log_contains("lost='2', first='2', last='3'");

  /* that was not ours, but the one set by idle-timeout() */
  cr_assert_not(log_proto_server_handle_timeout(server));
}

Test(relay_dgram_server, time_of_the_last_datagram_is_available)
{
  _send_numbered(relay, 1, 1);
  _fetch_messages(1);
  cr_assert_eq(_get_counter("input_last_received_timestamp_seconds", "peer_address", "127.0.0.1"), 1700000000);

  fake_time_add(7);
  _send_and_fetch_heartbeat(1, 2);
  cr_assert_eq(_get_counter("input_last_received_timestamp_seconds", "peer_address", "127.0.0.1"), 1700000007);
}

/* the network is down, so there's nothing else that would tell about the relay */
Test(relay_dgram_server, relays_are_not_forgotten_after_a_restart)
{
  PersistState *state = clean_and_create_persist_state_for_test("test_relay_dgram_server.persist");

  cr_assert(log_proto_server_restart_with_state(server, state, "s_relay"));
  _send_numbered(relay, 1, 1);
  _send_numbered(relay, 1, 4);
  _fetch_messages(2);
  fake_time_add(2);
  _send_and_fetch_heartbeat(1, 5);
  log_proto_server_free(server);
  close(relay);

  relay_stream_global_deinit();
  state = restart_persist_state(state);
  relay_stream_global_init();
  fake_time_add(3600);

  /* the counters of the previous run still exist in the test */
  driver_label = "after-restart";
  server = _create_server(&server_address);
  relay = _create_relay();
  cr_assert(log_proto_server_restart_with_state(server, state, "s_relay"));
  cr_assert_eq(_get_counter("input_last_received_timestamp_seconds", "peer_address", "127.0.0.1"), 1700000002);

  /* those were missing at the time of the restart */
  _assert_lost_events(0);
  start_grabbing_messages();
  for (gint i = 0; _get_timeout() > 0; i++)
    {
      cr_assert_lt(i, 3, "still waiting for the missing messages");
      fake_time_add(_get_timeout());
      cr_assert(log_proto_server_handle_timeout(server));
    }
  stop_grabbing_messages();
  _assert_lost_events(2);
  assert_grabbed_log_contains("peer_address='127.0.0.1'");

  /* the network works again */
  _send_numbered(relay, 1, 6);
  _fetch_messages(1);
  cr_assert_gt(_get_counter("input_last_received_timestamp_seconds", "peer_address", "127.0.0.1"), 1700003600);
  _let_time_pass();
  _assert_lost_events(3);

  log_proto_server_free(server);
  relay_stream_global_deinit();
  commit_and_destroy_persist_state(state);
  relay_stream_global_init();
  server = _create_server(&server_address);
}

Test(relay_dgram_server, encoding_is_rejected)
{
  log_proto_server_free(server);
  log_proto_server_options_set_encoding(&proto_server_options, "iso-8859-2");
  server = log_proto_relay_dgram_server_new(log_transport_udp_socket_new(_create_socket(&server_address)),
                                            get_inited_proto_server_options(), NULL);

  start_grabbing_messages();
  cr_assert_not(log_proto_server_validate_options(server));
  stop_grabbing_messages();
  assert_grabbed_log_contains("encoding() is not supported by transport(relay-udp)");
}

Test(relay_dgram_server, available_as_a_plugin)
{
  LogProtoClientFactory *client = log_proto_client_get_factory(&configuration->plugin_context, "relay-udp");

  cr_assert_not_null(client);
  cr_assert_eq(client->max_header_len, RELAY_HEADER_MAX_LEN);

  LogProtoServerFactory *server_factory = log_proto_server_get_factory(&configuration->plugin_context, "relay-udp");
  cr_assert_not_null(server_factory);
  cr_assert(log_proto_server_factory_is_proto_stateful(server_factory));
}

static void
setup(void)
{
  /* only a reference is stored */
  static StatsOptions stats_options;

  app_startup();
  init_proto_tests();
  stats_options_defaults(&stats_options);
  stats_options.level = STATS_LEVEL1;
  stats_reinit(&stats_options);
  fake_time(1700000000);

  proto_server_options.max_msg_size = TEST_LOG_MSG_SIZE;
  log_transport_aux_data_init(&aux);
  server = _create_server(&server_address);
  relay = _create_relay();
}

static void
teardown(void)
{
  close(relay);
  log_proto_server_free(server);
  log_transport_aux_data_destroy(&aux);
  deinit_proto_tests();
  app_shutdown();
}

TestSuite(relay_dgram_server, .init = setup, .fini = teardown);
