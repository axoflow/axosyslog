#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Tamás Kosztyu <tamas.kosztyu@axoflow.com>
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# As an additional exemption you are allowed to compile & link against the
# OpenSSL libraries as published by the OpenSSL project. See the file
# COPYING for details.
#
#############################################################################
import re
import socket
import time

from axosyslog_light.common.blocking import DEFAULT_TIMEOUT
from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

# throttle(1) keeps most of the messages in the queue while syslog-ng runs;
# only the deinit-time flush ignores the throttle
NUMBER_OF_MESSAGES = 20
MESSAGES = [f"deinit-flush-{i:02}" for i in range(NUMBER_OF_MESSAGES)]


def queued_events(config):
    return config.get_prometheus_samples([MetricFilter("syslogng_output_events_total", {"result": "queued"})])[0].value


def input_events(config):
    return sum(s.value for s in config.get_prometheus_samples([MetricFilter("syslogng_input_events_total", {})]))


def setup_throttled_path(config, port_allocator, destination_port, **destination_options):
    config.update_global_options(stats_level=2)
    network_source = config.create_network_source(ip="localhost", port=port_allocator())
    network_destination = config.create_network_destination(ip="127.0.0.1", port=destination_port, throttle=1, **destination_options)
    config.create_logpath(statements=[network_source, network_destination])
    return network_source, network_destination


def read_messages(connection, until=None):
    received = b""
    deadline = time.monotonic() + DEFAULT_TIMEOUT
    while time.monotonic() < deadline:
        messages = set(re.findall(r"deinit-flush-\d\d", received.decode()))
        if until is not None and until <= messages:
            return messages
        chunk = connection.recv(4096)
        if not chunk:
            break
        received += chunk
    return set(re.findall(r"deinit-flush-\d\d", received.decode()))


def test_memory_queue_is_drained_at_shutdown(config, syslog_ng, port_allocator):
    network_source, network_destination = setup_throttled_path(config, port_allocator, port_allocator())
    network_destination.start_listener()

    syslog_ng.start(config)
    network_source.write_logs(MESSAGES)
    network_destination.read_until_logs(MESSAGES[:1])

    syslog_ng.stop()
    assert network_destination.read_until_logs(MESSAGES[1:])


def test_reload_does_not_drain_the_queue(config, syslog_ng, port_allocator):
    network_source, network_destination = setup_throttled_path(config, port_allocator, port_allocator())
    network_destination.start_listener()

    syslog_ng.start(config)
    network_source.write_logs(MESSAGES)
    # throttle(1) lets only a few out in the seconds this takes
    assert wait_until_true(lambda: queued_events(config) >= NUMBER_OF_MESSAGES // 2)

    syslog_ng.reload(config)
    assert queued_events(config) >= NUMBER_OF_MESSAGES // 2


def test_reliable_disk_buffer_keeps_its_messages_at_shutdown(config, syslog_ng, port_allocator):
    port = port_allocator()
    network_source, network_destination = setup_throttled_path(
        config, port_allocator, port,
        disk_buffer={"reliable": "yes", "dir": "'.'", "capacity-bytes": "1MiB"},
    )

    peer = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    peer.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    peer.bind(("127.0.0.1", port))
    peer.listen(1)
    peer.settimeout(DEFAULT_TIMEOUT)
    try:
        syslog_ng.start(config)
        # the kernel accepts what syslog-ng writes, but this peer never reads it
        dead_connection, _ = peer.accept()
        dead_connection.settimeout(DEFAULT_TIMEOUT)

        network_source.write_logs(MESSAGES)
        assert wait_until_true(lambda: input_events(config) == NUMBER_OF_MESSAGES)
        syslog_ng.stop()

        save_line = syslog_ng.wait_for_message_in_console_log("Reliable disk-buffer state; operation='save'")[-1]
        saved = int(re.search(r"number_of_messages='(\d+)'", save_line).group(1))
        assert saved > 0

        # syslog-ng acked these when the kernel took them; a dead peer loses them
        acked_into_the_dead_connection = read_messages(dead_connection)
        dead_connection.close()
        assert len(acked_into_the_dead_connection) < NUMBER_OF_MESSAGES // 2

        del network_destination.options["throttle"]
        syslog_ng.start(config)
        connection, _ = peer.accept()
        connection.settimeout(DEFAULT_TIMEOUT)
        kept = set(MESSAGES) - acked_into_the_dead_connection
        assert kept <= read_messages(connection, until=kept)
        connection.close()
    finally:
        peer.close()
