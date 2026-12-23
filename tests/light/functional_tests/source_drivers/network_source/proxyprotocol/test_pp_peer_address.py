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
# $PEERIP and $PEERPORT are the address of the proxy, not of the original client
def test_pp_peer_address(config, syslog_ng, port_allocator):
    proxy_port = port_allocator()
    network_source = config.create_network_source(ip="localhost", port=port_allocator(), transport='"proxied-tcp"', flags="no-parse")
    file_destination = config.create_file_destination(
        file_name="output.log",
        template=r'"${SOURCEIP} ${SOURCEPORT} ${PEERIP} ${PEERPORT} ${MESSAGE}\n"',
    )
    config.create_logpath(statements=[network_source, file_destination])
    syslog_ng.start(config)

    network_source.write_logs_with_proxy_header(1, "1.1.1.1", "2.2.2.2", 3333, 4444, ["first", "second"], client_port=proxy_port)

    expected = f"1.1.1.1 3333 127.0.0.1 {proxy_port} "
    assert file_destination.read_logs(2) == [expected + "first", expected + "second"]
