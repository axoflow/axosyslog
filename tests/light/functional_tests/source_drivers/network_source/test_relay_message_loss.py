#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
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
import socket

import pytest
from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

TIMEOUT = 10


def receive_until(connection, expected_messages):
    data = b""
    while not all(message.encode() in data for message in expected_messages):
        chunk = connection.recv(65536)
        assert chunk, "the connection was closed too early"
        data += chunk
    return data


def get_lost_events(config):
    samples = config.get_prometheus_samples([MetricFilter("syslogng_input_lost_events_total", {"peer_address": "127.0.0.1"})])
    assert len(samples) == 1
    return samples[0].value


@pytest.mark.parametrize("lost_messages", [[], ["lost-1", "lost-2", "lost-3"]], ids=["nothing_lost", "lost"])
def test_messages_lost_with_a_broken_connection_are_counted(config, syslog_ng, port_allocator, lost_messages):
    proxy_port, node_port = port_allocator(), port_allocator()

    client_facing_source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    relay_destination = config.create_network_destination(ip="localhost", port=proxy_port, transport="relay", time_reopen=1)
    relay_source = config.create_network_source(ip="localhost", port=node_port, transport="relay")
    file_destination = config.create_file_destination(file_name="output.log", template=r'"${MESSAGE}\n"')
    config.create_logpath(statements=[client_facing_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])

    # sits between the relay destination and the relay source
    with socket.create_server(("localhost", proxy_port)) as proxy:
        proxy.settimeout(TIMEOUT)
        syslog_ng.start(config)

        def write_messages(messages):
            for message in messages:
                client_facing_source.write_log(f"<13>Dec 24 12:00:00 host app: {message}")

        def forward_messages(messages):
            connection, _ = proxy.accept()
            connection.settimeout(TIMEOUT)
            with connection, socket.create_connection(("localhost", node_port)) as node:
                write_messages(messages)
                node.sendall(receive_until(connection, messages))
                assert sorted(file_destination.read_logs(len(messages))) == messages

                # these are written successfully but never arrive
                write_messages(lost_messages)
                receive_until(connection, lost_messages)

        forward_messages(["first-1", "first-2"])
        assert get_lost_events(config) == 0
        forward_messages(["second-1", "second-2"])
        assert wait_until_true(lambda: get_lost_events(config) == len(lost_messages))
