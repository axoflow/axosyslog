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
import pytest
from axosyslog_light.common.file import copy_shared_file


@pytest.mark.parametrize("use_tls", [False, True], ids=["tcp", "tls"])
def test_relay_retains_the_metadata_of_the_client(config, syslog_ng, port_allocator, testcase_parameters, use_tls):
    client_facing_port = port_allocator()
    client_port = port_allocator()
    relay_port = port_allocator()
    source_options, destination_options = {}, {}
    if use_tls:
        source_options["tls"] = {
            "key-file": copy_shared_file(testcase_parameters, "server.key"),
            "cert-file": copy_shared_file(testcase_parameters, "server.crt"),
            "peer-verify": '"optional-untrusted"',
        }
        destination_options["tls"] = {"peer-verify": '"optional-untrusted"'}

    client_facing_source = config.create_network_source(ip="localhost", port=client_facing_port, transport="tcp")
    relay_destination = config.create_network_destination(
        ip="localhost", port=relay_port, transport="relay", time_reopen=1, **destination_options,
    )
    relay_source = config.create_network_source(ip="localhost", port=relay_port, transport="relay", **source_options)
    template = r'"${SOURCEIP} ${SOURCEPORT} ${DESTIP} ${DESTPORT} ${PROTO} ${TRANSPORT} ${R_UNIXTIME} ${MESSAGE}\n"'
    received_on_relay = config.create_file_destination(file_name="relay.log", template=template)
    received_on_node = config.create_file_destination(file_name="node.log", template=template)
    config.create_logpath(statements=[client_facing_source, received_on_relay, relay_destination])
    config.create_logpath(statements=[relay_source, received_on_node])
    syslog_ng.start(config)

    client_facing_source.write_log("<13>Dec 23 12:00:00 host app: message", client_port=client_port)

    log = received_on_node.read_log()
    assert log.startswith(f"127.0.0.1 {client_port} 127.0.0.1 {client_facing_port} 6 bsdsyslog+tcp ")
    assert log.endswith(" message")
    assert log == received_on_relay.read_log()


def test_relay_tcp_is_an_alias_of_relay(config, syslog_ng, port_allocator):
    port = port_allocator()
    generator_source = config.create_example_msg_generator_source(num=1, template=config.stringify("app: message"))
    relay_destination = config.create_network_destination(ip="localhost", port=port, transport="relay-tcp", time_reopen=1)
    relay_source = config.create_network_source(ip="localhost", port=port, transport="relay-tcp")
    file_destination = config.create_file_destination(file_name="output.log", template=r'"${TRANSPORT} ${MESSAGE}\n"')
    config.create_logpath(statements=[generator_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])
    syslog_ng.start(config)

    assert file_destination.read_log() == "bsdsyslog+relay message"


def test_messages_are_numbered(config, syslog_ng, port_allocator):
    port = port_allocator()
    generator_source = config.create_example_msg_generator_source(num=3, freq=0.01, template=config.stringify("message"))
    relay_destination = config.create_network_destination(ip="localhost", port=port, transport="relay", time_reopen=1)
    relay_source = config.create_network_source(ip="localhost", port=port, transport="relay")
    file_destination = config.create_file_destination(
        file_name="output.log", template=r'"${HOSTID} ${.relay.stream_id} ${.relay.seqnum}\n"',
    )
    config.create_logpath(statements=[generator_source, relay_destination])
    config.create_logpath(statements=[relay_source, file_destination])
    syslog_ng.start(config)

    host_ids, stream_ids, numbers = zip(*[log.split() for log in file_destination.read_logs(3)])
    assert numbers == ("1", "2", "3")
    assert len(set(stream_ids)) == 1
    assert stream_ids[0].startswith(f"{host_ids[0]}@")


def test_uniqid_is_the_same_on_each_receiver(config, syslog_ng, port_allocator):
    ports = [port_allocator(), port_allocator()]
    template = r'"${UNIQID} ${HOSTID}@${RCPTID}\n"'
    config.update_global_options(use_uniqid="yes")
    generator_source = config.create_example_msg_generator_source(num=3, freq=0.01, template=config.stringify("message"))
    sent = config.create_file_destination(file_name="sent.log", template=template)
    relay_destinations = [
        config.create_network_destination(ip="localhost", port=port, transport="relay", time_reopen=1) for port in ports
    ]
    config.create_logpath(statements=[generator_source, sent, *relay_destinations])

    received = []
    for port in ports:
        relay_source = config.create_network_source(ip="localhost", port=port, transport="relay")
        received.append(config.create_file_destination(file_name=f"received-{port}.log", template=template))
        config.create_logpath(statements=[relay_source, received[-1]])
    syslog_ng.start(config)

    ids = sent.read_logs(3)
    assert len(set(ids)) == 3
    for file_destination in received:
        assert file_destination.read_logs(3) == ids


# relay is never detected automatically, as its sender has to be trusted
def test_relay_is_rejected_by_transport_auto(config, syslog_ng, port_allocator):
    port = port_allocator()
    generator_source = config.create_example_msg_generator_source(num=1, template=config.stringify("message"))
    relay_destination = config.create_network_destination(ip="localhost", port=port, transport="relay", time_reopen=1)
    auto_source = config.create_network_source(ip="localhost", port=port, transport="auto")
    file_destination = config.create_file_destination(file_name="output.log")
    config.create_logpath(statements=[generator_source, relay_destination])
    config.create_logpath(statements=[auto_source, file_destination])
    syslog_ng.start(config)

    assert syslog_ng.wait_for_message_in_console_log("Binary data detected during protocol auto-detection") != []
