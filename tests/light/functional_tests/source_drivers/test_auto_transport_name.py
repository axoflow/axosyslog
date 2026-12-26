#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
# Copyright (c) 2026 Axoflow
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
from axosyslog_light.common.file import copy_shared_file
from axosyslog_light.driver_io.network.network_io import NetworkIO

TCP = NetworkIO.Transport.TCP
TLS = NetworkIO.Transport.TLS
MESSAGE = "<13>Dec 24 12:00:00 host app: message"
TEMPLATE = r'"${TRANSPORT} ${MESSAGE}\n"'


@pytest.mark.parametrize(
    ("driver", "expected_names"),
    [
        (
            "network", {
                (TCP, False): "bsdsyslog+tcp",
                (TLS, False): "bsdsyslog+tls",
                (TCP, True): "bsdsyslog+framed-tcp",
                (TLS, True): "bsdsyslog+framed-tls",
            },
        ),
        (
            "syslog", {
                (TCP, False): "rfc5424+tcp",
                (TLS, False): "rfc5424+tls",
                (TCP, True): "rfc6587",
                (TLS, True): "rfc5425",
            },
        ),
    ],
    ids=["network", "syslog"],
)
def test_transport_auto_reports_the_detected_transport(config, syslog_ng, port_allocator, testcase_parameters, driver, expected_names):
    source = getattr(config, f"create_{driver}_source")(
        ip="localhost",
        port=port_allocator(),
        transport="auto",
        tls={
            "key-file": copy_shared_file(testcase_parameters, "server.key"),
            "cert-file": copy_shared_file(testcase_parameters, "server.crt"),
            "peer-verify": "optional-untrusted",
            "optional": "yes",
        },
    )
    file_destination = config.create_file_destination(file_name="output.log", template=TEMPLATE)
    config.create_logpath(statements=[source, file_destination])
    syslog_ng.start(config)

    for (transport, framed), expected_name in expected_names.items():
        source.write_log(MESSAGE, transport=transport, framed=framed)
        assert file_destination.read_log() == f"{expected_name} message"


def test_detected_transport_is_kept_across_reloads(config, syslog_ng, port_allocator):
    port = port_allocator()
    source = config.create_network_source(ip="localhost", port=port, transport="auto")
    file_destination = config.create_file_destination(file_name="output.log", template=TEMPLATE)
    config.create_logpath(statements=[source, file_destination])
    syslog_ng.start(config)

    with socket.create_connection(("localhost", port)) as client:
        client.sendall(f"{MESSAGE}\n".encode())
        assert file_destination.read_log() == "bsdsyslog+tcp message"

        syslog_ng.reload(config)

        client.sendall(f"{MESSAGE}\n".encode())
        assert file_destination.read_log() == "bsdsyslog+tcp message"
