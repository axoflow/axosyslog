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
from axosyslog_light.helpers.loggen.loggen import LoggenStartParams

NUMBER_OF_MESSAGES = 10
TEMPLATE = r'"${SOURCEIP} ${SOURCEPORT} ${DESTIP} ${DESTPORT} ${TRANSPORT} ${HOST} ${PROGRAM} ${MESSAGE}\n"'


def _start(config, syslog_ng, source):
    # don't look up the made up addresses
    config.update_global_options(keep_hostname="yes", use_dns="no")
    file_destination = config.create_file_destination(file_name="output.log", template=TEMPLATE)
    config.create_logpath(statements=[source, file_destination])
    syslog_ng.start(config)
    return file_destination


@pytest.mark.parametrize("use_tls", [False, True], ids=["tcp", "tls"])
def test_loggen_relay(config, port_allocator, syslog_ng, loggen, testcase_parameters, use_tls):
    options = {}
    if use_tls:
        options["tls"] = {
            "key-file": copy_shared_file(testcase_parameters, "server.key"),
            "cert-file": copy_shared_file(testcase_parameters, "server.crt"),
            "peer-verify": '"optional-untrusted"',
        }
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="relay", **options)
    file_destination = _start(config, syslog_ng, source)

    loggen.start(
        LoggenStartParams(
            target=source.options["ip"], port=source.options["port"], inet=not use_tls, use_ssl=use_tls, relay=True,
            proxy_src_ip="10.0.0.1", proxy_src_port=5555, proxy_dst_ip="10.0.0.2", proxy_dst_port=601, number=NUMBER_OF_MESSAGES,
        ),
    )

    logs = file_destination.read_logs(NUMBER_OF_MESSAGES)
    for seq, log in enumerate(logs):
        assert log.startswith(f"10.0.0.1 5555 10.0.0.2 601 bsdsyslog+tcp localhost prg00000 seq: {seq:010}, ")


# the header has the length of the message, so there must be no framing within it
@pytest.mark.parametrize("read_file", [False, True], ids=["generated", "read_file"])
def test_loggen_relay_with_syslog_proto(config, port_allocator, syslog_ng, loggen, read_file):
    options = {}
    if read_file:
        with open("input.log", "w") as f:
            f.write("<13>1 2026-12-23T12:00:00+01:00 localhost prg00000 1234 - - seq: from file\n" * NUMBER_OF_MESSAGES)
        options["read_file"] = "input.log"
    source = config.create_syslog_source(ip="localhost", port=port_allocator(), transport="relay")
    file_destination = _start(config, syslog_ng, source)

    loggen.start(
        LoggenStartParams(
            target=source.options["ip"], port=source.options["port"], inet=True, relay=True, syslog_proto=True,
            number=NUMBER_OF_MESSAGES, **options,
        ),
    )

    logs = file_destination.read_logs(NUMBER_OF_MESSAGES)
    for log in logs:
        assert log.startswith("192.168.1.1 10000 192.168.0.1 514 rfc5424+tcp localhost prg00000 seq: ")


def test_loggen_relay_over_udp(config, port_allocator, syslog_ng, loggen):
    source = config.create_syslog_source(ip="localhost", port=port_allocator(), transport="relay-udp")
    file_destination = _start(config, syslog_ng, source)

    loggen.start(
        LoggenStartParams(
            target=source.options["ip"], port=source.options["port"], inet=True, dgram=True, relay=True, syslog_proto=True,
            number=NUMBER_OF_MESSAGES,
        ),
    )

    logs = file_destination.read_logs(NUMBER_OF_MESSAGES)
    for log in logs:
        assert log.startswith("192.168.1.1 10000 192.168.0.1 514 rfc5424+tcp localhost prg00000 seq: ")
