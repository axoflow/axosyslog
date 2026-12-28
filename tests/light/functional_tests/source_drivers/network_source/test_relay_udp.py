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
from axosyslog_light.common.blocking import wait_until_true_custom
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

TIMEOUT = 10


def get_lost_events(config, peer_address):
    samples = config.get_prometheus_samples([MetricFilter("syslogng_input_lost_events_total", {"peer_address": peer_address})])
    assert len(samples) == 1
    return samples[0].value


def test_relay_udp_retains_the_metadata_of_the_client(config, syslog_ng, port_allocator):
    client_facing_port, client_port, relay_port = port_allocator(), port_allocator(), port_allocator()

    client_facing_source = config.create_network_source(ip="localhost", port=client_facing_port, transport="tcp")
    relay_destination = config.create_network_destination(ip="localhost", port=relay_port, transport="relay-udp", localip="127.0.0.2")
    relay_source = config.create_network_source(ip="localhost", port=relay_port, transport="relay-udp")
    template = r'"${SOURCEIP} ${SOURCEPORT} ${DESTIP} ${DESTPORT} ${PROTO} ${TRANSPORT} ${R_UNIXTIME} ${MESSAGE}\n"'
    received_on_relay = config.create_file_destination(file_name="relay.log", template=template)
    received_on_node = config.create_file_destination(file_name="node.log", template=template)
    relay_address = config.create_file_destination(file_name="peer.log", template=r'"${PEERIP}\n"')
    config.create_logpath(statements=[client_facing_source, received_on_relay, relay_destination])
    config.create_logpath(statements=[relay_source, received_on_node, relay_address])
    syslog_ng.start(config)

    client_facing_source.write_log("<13>Dec 24 12:00:00 host app: message", client_port=client_port)

    log = received_on_node.read_log()
    assert log.startswith(f"127.0.0.1 {client_port} 127.0.0.1 {client_facing_port} 6 bsdsyslog+tcp ")
    assert log.endswith(" message")
    assert log == received_on_relay.read_log()
    assert relay_address.read_log() == "127.0.0.2"
    assert get_lost_events(config, "127.0.0.2") == 0


def test_lost_datagrams_are_counted(config, syslog_ng, port_allocator):
    network_port, node_port = port_allocator(), port_allocator()

    generator_source = config.create_example_msg_generator_source(num=10, freq=0.01, template=config.stringify("app: message"))
    relay_destination = config.create_network_destination(ip="localhost", port=network_port, transport="relay-udp")
    relay_source = config.create_network_source(ip="localhost", port=node_port, transport="relay-udp")
    file_destination = config.create_file_destination(file_name="output.log", template=r'"${MESSAGE}\n"')
    config.create_logpath(statements=[generator_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])

    # stands for the network between the relay destination and the relay source
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as network:
        network.bind(("127.0.0.1", network_port))
        network.settimeout(TIMEOUT)
        syslog_ng.start(config)

        datagrams = [network.recv(65536) for _ in range(10)]
        # the third and the eighth one are lost, some others are reordered
        received = [1, 0, 3, 6, 5, 4, 8, 9]
        for i in received:
            network.sendto(datagrams[i], ("127.0.0.1", node_port))
        assert file_destination.read_logs(len(received)) == ["message"] * len(received)
        assert get_lost_events(config, "127.0.0.1") == 0

        # nothing else is received, the heartbeats of the destination are not forwarded
        assert wait_until_true_custom(lambda: get_lost_events(config, "127.0.0.1") > 0, timeout=30, poll_freq=0.5)
        assert get_lost_events(config, "127.0.0.1") == 2


def test_duplicated_datagrams_have_the_same_number(config, syslog_ng, port_allocator):
    network_port, node_port = port_allocator(), port_allocator()

    generator_source = config.create_example_msg_generator_source(num=3, freq=0.01, template=config.stringify("app: message"))
    relay_destination = config.create_network_destination(ip="localhost", port=network_port, transport="relay-udp")
    relay_source = config.create_network_source(ip="localhost", port=node_port, transport="relay-udp")
    file_destination = config.create_file_destination(file_name="output.log", template=r'"${.relay.stream_id} ${.relay.seqnum}\n"')
    config.create_logpath(statements=[generator_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as network:
        network.bind(("127.0.0.1", network_port))
        network.settimeout(TIMEOUT)
        syslog_ng.start(config)

        datagrams = [network.recv(65536) for _ in range(3)]
        for i in [0, 1, 0, 2, 2]:
            network.sendto(datagrams[i], ("127.0.0.1", node_port))
        ids = [log.split() for log in file_destination.read_logs(5)]

    assert [seqnum for _, seqnum in ids] == ["1", "2", "1", "3", "3"]
    assert len({stream_id for stream_id, _ in ids}) == 1


def is_heartbeat(datagram):
    return datagram[15] & 1


def test_loss_is_noticed_without_further_messages(config, syslog_ng, port_allocator):
    network_port, node_port = port_allocator(), port_allocator()

    generator_source = config.create_example_msg_generator_source(num=10, freq=0.01, template=config.stringify("app: message"))
    relay_destination = config.create_network_destination(ip="localhost", port=network_port, transport="relay-udp")
    relay_source = config.create_network_source(ip="localhost", port=node_port, transport="relay-udp")
    file_destination = config.create_file_destination(file_name="output.log", template=r'"${MESSAGE}\n"')
    config.create_logpath(statements=[generator_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as network:
        network.bind(("127.0.0.1", network_port))
        network.settimeout(TIMEOUT)
        syslog_ng.start(config)

        # the last three messages are lost
        for i in range(10):
            datagram = network.recv(65536)
            assert not is_heartbeat(datagram)
            if i < 7:
                network.sendto(datagram, ("127.0.0.1", node_port))
        assert file_destination.read_logs(7) == ["message"] * 7

        def are_lost_events_counted():
            datagram = network.recv(65536)
            assert is_heartbeat(datagram)
            network.sendto(datagram, ("127.0.0.1", node_port))
            return get_lost_events(config, "127.0.0.1") > 0

        assert wait_until_true_custom(are_lost_events_counted, timeout=40, poll_freq=0)
        assert get_lost_events(config, "127.0.0.1") == 3
        assert syslog_ng.wait_for_message_in_console_log("lost='3', first='8', last='10'") != []


def test_loss_is_noticed_after_a_restart(config, syslog_ng, port_allocator):
    network_port, node_port = port_allocator(), port_allocator()

    generator_source = config.create_example_msg_generator_source(num=10, freq=0.01, template=config.stringify("app: message"))
    relay_destination = config.create_network_destination(ip="localhost", port=network_port, transport="relay-udp")
    relay_source = config.create_network_source(ip="localhost", port=node_port, transport="relay-udp")
    file_destination = config.create_file_destination(file_name="output.log", template=r'"${MESSAGE}\n"')
    config.create_logpath(statements=[generator_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as network:
        network.bind(("127.0.0.1", network_port))
        network.settimeout(TIMEOUT)
        syslog_ng.start(config)

        datagrams = [network.recv(65536) for _ in range(10)]
        for datagram in datagrams[:4]:
            network.sendto(datagram, ("127.0.0.1", node_port))
        assert file_destination.read_logs(4) == ["message"] * 4

        # 5 and 6 would have arrived in the meantime
        syslog_ng.restart(config)
        for datagram in datagrams[6:]:
            network.sendto(datagram, ("127.0.0.1", node_port))
        assert file_destination.read_logs(4) == ["message"] * 4

        assert wait_until_true_custom(lambda: get_lost_events(config, "127.0.0.1") > 0, timeout=30, poll_freq=0.5)
        assert get_lost_events(config, "127.0.0.1") == 2


# the header and the message have to fit into the same datagram
def test_long_message_is_truncated(config, syslog_ng, port_allocator):
    client_facing_port, relay_port = port_allocator(), port_allocator()

    client_facing_source = config.create_network_source(ip="localhost", port=client_facing_port, transport="tcp")
    relay_destination = config.create_network_destination(
        ip="localhost", port=relay_port, transport="relay-udp", template=r'"${MESSAGE}"',
    )
    relay_source = config.create_network_source(ip="localhost", port=relay_port, transport="relay-udp", flags="no-parse")
    file_destination = config.create_file_destination(file_name="output.log", template=r'"${MESSAGE}\n"')
    config.create_logpath(statements=[client_facing_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])
    syslog_ng.start(config)

    with socket.create_connection(("localhost", client_facing_port)) as client:
        for message in ["x" * 65400, "short message"]:
            client.sendall(f"<13>Dec 24 12:00:00 host app: {message}\n".encode())

    assert file_destination.read_logs(2) == ["x" * (65507 - 2048), "short message"]


def test_relay_udp_is_incompatible_with_spoof_source(config, syslog_ng, port_allocator):
    generator_source = config.create_example_msg_generator_source(num=1, template=config.stringify("message"))
    relay_destination = config.create_network_destination(
        ip="localhost", port=port_allocator(), transport="relay-udp", spoof_source="yes",
    )
    config.create_logpath(statements=[generator_source, relay_destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    assert syslog_ng.is_message_in_console_log("spoof-source() can't be used with transport(relay-udp)")
