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
import shutil
import socket
import struct
import time

import pytest
from axosyslog_light.common.blocking import wait_until_true_custom
from axosyslog_light.syslog_ng.syslog_ng import SyslogNg
from axosyslog_light.syslog_ng.syslog_ng_docker_executor import SyslogNgDockerExecutor
from axosyslog_light.syslog_ng.syslog_ng_local_executor import SyslogNgLocalExecutor
from axosyslog_light.syslog_ng.syslog_ng_paths import SyslogNgPaths
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter
from axosyslog_light.syslog_ng_ctl.syslog_ng_ctl import SyslogNgCtl
from axosyslog_light.syslog_ng_ctl.syslog_ng_ctl_docker_executor import SyslogNgCtlDockerExecutor
from axosyslog_light.syslog_ng_ctl.syslog_ng_ctl_local_executor import SyslogNgCtlLocalExecutor

# Whatever is lost on its way through a data diode can't be sent again
# automatically, so all of it has to be noticed.

HEARTBEAT_INTERVAL = 5

# see lib/logproto/relay-header.h
FIXED_HEADER = struct.Struct("!3sBHBBIIQ")
ADDRESSES_LEN = {0: 0, 4: 12, 6: 36}
SEQUENCE = struct.Struct("!HHQQ")
SEQUENCE_TYPE = 6
HEARTBEAT_FLAG = 1


def is_heartbeat(datagram):
    return FIXED_HEADER.unpack_from(datagram)[6] & HEARTBEAT_FLAG


def forge_datagram(datagram, number, stream_id=None):
    sequence_pos = FIXED_HEADER.size + ADDRESSES_LEN[FIXED_HEADER.unpack_from(datagram)[3]]
    tlv_type, tlv_len, original_stream_id, _ = SEQUENCE.unpack_from(datagram, sequence_pos)
    assert tlv_type == SEQUENCE_TYPE

    forged = bytearray(datagram)
    SEQUENCE.pack_into(forged, sequence_pos, tlv_type, tlv_len, stream_id or original_stream_id, number)
    return bytes(forged)


class Sender:
    """The syslog-ng on the other side of the diode."""

    def __init__(self, syslog_ng, config, source_port):
        self.syslog_ng = syslog_ng
        self.config = config
        self.source_port = source_port

    def start(self):
        self.syslog_ng.start(self.config)

    def restart(self):
        self.syslog_ng.restart(self.config)

    def write_messages(self, messages):
        with socket.create_connection(("localhost", self.source_port)) as client:
            client.sendall("".join(f"<13>Dec 24 12:00:00 host app: {message}\n" for message in messages).encode())


class Diode:
    """Never sends anything back, so none of the sides knows whether the other one is running."""

    def __init__(self, input_socket, output_port, sender, received_messages):
        self.socket = input_socket
        self.output_port = output_port
        self.sender = sender
        self.received_messages = received_messages
        self.counter = 0

    def _send_messages(self, count):
        messages = [f"message-{self.counter + i:06}" for i in range(count)]
        self.counter += count
        self.sender.write_messages(messages)
        return messages

    def _receive(self):
        return self.socket.recv(65536)

    def _receive_message(self):
        while is_heartbeat(datagram := self._receive()):
            pass
        return datagram

    def inject(self, datagram):
        self.socket.sendto(datagram, ("127.0.0.1", self.output_port))

    def deliver_messages(self, count):
        messages = self._send_messages(count)
        datagrams = [self._receive_message() for _ in messages]
        for datagram in datagrams:
            self.inject(datagram)
        assert self.received_messages.read_logs(count) == messages
        return datagrams

    def lose_messages(self, count):
        # not more than what fits into the socket buffer, so that we see all of them
        while count > 0:
            for _ in self._send_messages(min(count, 100)):
                self._receive_message()
            count -= 100

    def deliver_heartbeat(self):
        while not is_heartbeat(datagram := self._receive()):
            pass
        self.inject(datagram)


class Receiver:
    def __init__(self, syslog_ng, config):
        self.syslog_ng = syslog_ng
        self.config = config

    def start(self):
        self.syslog_ng.start(self.config)

    def restart(self):
        self.syslog_ng.restart(self.config)

    def _get_metric(self, name):
        samples = self.config.get_prometheus_samples([MetricFilter(name, {"transport": "relay-udp", "peer_address": "127.0.0.1"})])
        assert len(samples) == 1
        return samples[0].value

    def get_lost_events(self):
        return self._get_metric("syslogng_input_lost_events_total")

    def get_last_received(self):
        return self._get_metric("syslogng_input_last_received_timestamp_seconds")

    def assert_lost_events(self, expected, idle_func=lambda: None):
        def are_lost_events_counted():
            idle_func()
            return self.get_lost_events() >= expected

        assert wait_until_true_custom(are_lost_events_counted, timeout=60, poll_freq=0.5), \
            f"lost events: {self.get_lost_events()}, expected: {expected}"

        # nothing is counted later either
        time.sleep(1)
        assert self.get_lost_events() == expected


def create_sender_instance(request, testcase_parameters, teardown):
    paths = SyslogNgPaths(testcase_parameters).set_syslog_ng_paths("sender")
    if request.config.getoption("--runner") == "docker":
        container_name = f"{request.getfixturevalue('container_name')}_sender"
        executor = SyslogNgDockerExecutor(container_name, request.config.getoption("--docker-image"))
        ctl_executor = SyslogNgCtlDockerExecutor(container_name)
    else:
        executor = SyslogNgLocalExecutor(paths.get_syslog_ng_bin(), testcase_parameters)
        ctl_executor = SyslogNgCtlLocalExecutor(paths.get_syslog_ng_ctl_bin(), paths.get_control_socket_path())

    syslog_ng = SyslogNg(executor, SyslogNgCtl(paths, ctl_executor), paths, testcase_parameters, teardown)
    teardown.register_process_stop_callback(syslog_ng.stop)
    return syslog_ng


@pytest.fixture
def receiver_port(port_allocator):
    return port_allocator()


@pytest.fixture
def receiver(config, syslog_ng, receiver_port):
    relay_source = config.create_network_source(ip="localhost", port=receiver_port, transport="relay-udp", flags="no-parse")
    received_messages = config.create_file_destination(file_name="output.log", template=r'"${MESSAGE}\n"')
    received_uniqids = config.create_file_destination(file_name="uniqids.log", template=r'"${UNIQID}\n"')
    config.create_logpath(statements=[relay_source, received_messages, received_uniqids])

    receiver = Receiver(syslog_ng, config)
    receiver.received_messages = received_messages
    receiver.received_uniqids = received_uniqids
    receiver.start()
    return receiver


@pytest.fixture
def diode(request, testcase_parameters, config_version, teardown, port_allocator, receiver, receiver_port):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as input_socket:
        input_socket.bind(("127.0.0.1", 0))
        input_socket.settimeout(4 * HEARTBEAT_INTERVAL)

        syslog_ng = create_sender_instance(request, testcase_parameters, teardown)
        config = syslog_ng.create_config(config_version, teardown)
        config.update_global_options(use_uniqid="yes")
        source_port = port_allocator()
        source = config.create_network_source(ip="localhost", port=source_port, transport="tcp")
        destination = config.create_network_destination(
            ip="127.0.0.1", port=input_socket.getsockname()[1], transport="relay-udp", template=r'"${MESSAGE}"',
        )
        config.create_logpath(statements=[source, destination])

        sender = Sender(syslog_ng, config, source_port)
        sender.start()
        yield Diode(input_socket, receiver_port, sender, receiver.received_messages)


def test_receiver_is_restarted(receiver, diode):
    diode.deliver_messages(10)
    receiver.syslog_ng.stop()
    diode.lose_messages(20)
    receiver.start()
    diode.deliver_messages(10)
    receiver.assert_lost_events(20)


def test_loss_report_tells_which_messages_to_look_for(receiver, diode):
    diode.deliver_messages(10)
    diode.lose_messages(20)
    diode.deliver_messages(10)
    receiver.assert_lost_events(20)

    uniqids = receiver.received_uniqids.read_logs(20)
    assert len(set(uniqids)) == 20
    report, = receiver.syslog_ng.wait_for_message_in_console_log("lost='20', first='11', last='30'")
    assert f"previous_uniqid='{uniqids[9]}', next_uniqid='{uniqids[10]}'" in report


def test_last_messages_are_lost_before_a_silent_period(receiver, diode):
    diode.deliver_messages(10)
    diode.lose_messages(20)
    receiver.assert_lost_events(20, idle_func=diode.deliver_heartbeat)
    assert receiver.syslog_ng.wait_for_message_in_console_log("lost='20', first='11', last='30'") != []


def test_sender_is_restarted(receiver, diode):
    diode.deliver_messages(10)
    diode.lose_messages(10)
    diode.sender.restart()
    diode.deliver_messages(10)
    receiver.assert_lost_events(10)


def test_sender_is_killed(receiver, diode):
    diode.deliver_messages(10)
    diode.lose_messages(10)
    diode.sender.syslog_ng.kill()
    diode.sender.start()
    diode.deliver_messages(10)
    receiver.assert_lost_events(10)


def test_receiver_is_killed(receiver, diode):
    diode.deliver_messages(10)
    receiver.syslog_ng.kill()
    diode.lose_messages(10)
    receiver.start()
    diode.deliver_messages(10)
    receiver.assert_lost_events(10)


# the receiver keeps track of about 16000 messages one by one
def test_lots_of_messages_are_sent_while_the_receiver_is_down(receiver, diode):
    diode.deliver_messages(10)
    receiver.syslog_ng.stop()
    diode.lose_messages(40000)
    receiver.start()
    diode.deliver_messages(10)
    receiver.assert_lost_events(40000)


def test_lots_of_messages_are_lost_while_the_sender_is_restarted(receiver, diode):
    diode.deliver_messages(10)
    diode.lose_messages(20000)
    diode.sender.restart()
    diode.lose_messages(20000)
    diode.deliver_messages(10)
    receiver.assert_lost_events(40000)


@pytest.mark.parametrize("stream_id, number", [(None, 2 ** 40), (0x123456789ABCDEF, 10000)], ids=["same_stream", "new_stream"])
def test_loss_is_noticed_after_a_forged_number(receiver, diode, stream_id, number):
    datagrams = diode.deliver_messages(10)
    diode.inject(forge_datagram(datagrams[-1], number, stream_id))
    assert receiver.received_messages.read_log() == "message-000009"
    diode.lose_messages(5)
    diode.deliver_messages(5)
    receiver.assert_lost_events(5)


def test_first_messages_are_lost(receiver, diode):
    diode.lose_messages(10)
    diode.deliver_messages(10)
    receiver.assert_lost_events(10)
    assert receiver.syslog_ng.wait_for_message_in_console_log("lost='10', first='1', last='10'") != []


# the numbers of the lost messages were already received once, before the persist file was restored
def test_old_persist_file_is_restored_on_the_sender(receiver, diode):
    sender = diode.sender
    persist_path = sender.syslog_ng.instance_paths.get_persist_path()

    diode.deliver_messages(10)
    sender.syslog_ng.stop()
    shutil.copy(persist_path, "backup.persist")
    sender.start()
    diode.deliver_messages(20)
    sender.syslog_ng.stop()
    shutil.copy("backup.persist", persist_path)
    sender.start()

    diode.lose_messages(20)
    diode.deliver_messages(10)
    receiver.assert_lost_events(20)
    assert receiver.syslog_ng.wait_for_message_in_console_log("The numbering of messages received from another syslog-ng") != []


def test_receiver_is_restarted_while_the_network_is_down(receiver, diode):
    diode.deliver_messages(10)
    last_received = receiver.get_last_received()
    assert time.time() - 30 < last_received <= time.time()

    time.sleep(2)
    receiver.restart()
    assert receiver.get_last_received() == last_received
    assert receiver.get_lost_events() == 0
