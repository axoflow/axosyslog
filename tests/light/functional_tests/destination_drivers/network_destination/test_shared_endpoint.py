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
import socketserver
import threading

from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

NUM_MESSAGES = 10


def _messages(tag):
    return ["{} {:03d}".format(tag, i) for i in range(NUM_MESSAGES)]


def _syslog_lines(messages):
    return ["<13>Oct 11 22:14:15 host prog: {}".format(message) for message in messages]


class _LineCollector(socketserver.ThreadingTCPServer):
    """accepts any number of connections, unlike the listener of network() destinations in the framework"""

    allow_reuse_address = True
    daemon_threads = True

    class _Handler(socketserver.StreamRequestHandler):
        def handle(self):
            for line in self.rfile:
                self.server.lines.append(line.decode(errors="replace"))

    def __init__(self, port):
        self.lines = []
        super().__init__(("127.0.0.1", port), self._Handler)

    def start(self):
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def stop(self):
        self.shutdown()
        self.server_close()

    def has_all(self, messages):
        return all(any(message in line for line in self.lines) for message in messages)


def _endpoint_reachable(config, port):
    labels = {"transport": "tcp", "address": "127.0.0.1:{}".format(port)}
    return [int(sample.value) for sample in config.get_prometheus_samples([MetricFilter("syslogng_endpoint_reachable", labels)])]


def test_destinations_sharing_an_endpoint_recover_together(config, syslog_ng, port_allocator):
    port = port_allocator()

    # retries every second, but has nothing to send: it only finds out when the server is back
    idle_source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    prober = config.create_network_destination(
        ip="127.0.0.1", port=port, transport="tcp", time_reopen=1, persist_name=config.stringify("prober"),
    )
    config.create_logpath(statements=[idle_source, prober])

    # log {
    #     source(source);
    #     log {
    #         log { destination(primary); flags(final); };
    #         log { destination(secondary); flags(final); };
    #         flags(destination-failover);
    #     };
    # };
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    primary = config.create_network_destination(ip="127.0.0.1", port=port, transport="tcp", time_reopen=3600)
    secondary = config.create_file_destination(file_name="secondary.log")
    alternatives = [
        config.create_inner_logpath(statements=[primary], flags="final"),
        config.create_inner_logpath(statements=[secondary], flags="final"),
    ]
    config.create_logpath(statements=[source, config.create_inner_logpath(statements=alternatives, flags="destination-failover")])

    syslog_ng.start(config)
    # both destinations failed their first attempt
    syslog_ng.wait_for_messages_in_console_log(["time_reopen='1'", "time_reopen='3600'"])
    assert wait_until_true(lambda: _endpoint_reachable(config, port) == [0])

    failover_messages = _messages("failover")
    source.write_logs(_syslog_lines(failover_messages))
    assert len(secondary.read_until_logs(failover_messages)) == NUM_MESSAGES

    # the prober reconnects within a second, the primary follows it instead of waiting for its time-reopen()
    server = _LineCollector(port)
    server.start()
    try:
        syslog_ng.wait_for_messages_in_console_log(["Syslog connection established", "Syslog connection established"])
        assert _endpoint_reachable(config, port) == [1]

        failback_messages = _messages("failback")
        source.write_logs(_syslog_lines(failback_messages))
        assert wait_until_true(lambda: server.has_all(failback_messages))
    finally:
        server.stop()
