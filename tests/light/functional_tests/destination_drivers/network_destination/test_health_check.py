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
from pathlib import Path

import pytest
from axosyslog_light.common.blocking import wait_until_true

NUM_MESSAGES = 10


def _messages(tag):
    return ["{} {:03d}".format(tag, i) for i in range(NUM_MESSAGES)]


def _syslog_lines(messages):
    return ["<13>Oct 11 22:14:15 host prog: {}".format(message) for message in messages]


class _LineCollector(socketserver.ThreadingTCPServer):
    """stopping it closes the listener, but keeps the established connections open"""

    allow_reuse_address = True
    daemon_threads = True

    class _Handler(socketserver.StreamRequestHandler):
        def handle(self):
            for line in self.rfile:
                self.server.lines.append(line.decode(errors="replace"))

    def __init__(self, port):
        self.lines = []
        super().__init__(("127.0.0.1", port), self._Handler)
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def stop_listening(self):
        self.shutdown()
        self.server_close()

    def has_all(self, messages):
        return all(any(message in line for line in self.lines) for message in messages)


class _ClosingServer(socketserver.ThreadingTCPServer):
    """accepts connections and closes them right away: enough for tcp-connect(), drivers fail fast"""

    allow_reuse_address = True
    daemon_threads = True

    class _Handler(socketserver.BaseRequestHandler):
        def handle(self):
            pass

    def __init__(self, port):
        super().__init__(("127.0.0.1", port), self._Handler)
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def stop_listening(self):
        self.shutdown()
        self.server_close()


def _create_failover_config(config, port_allocator, health_check, time_reopen=1):
    # log {
    #     source(source);
    #     log {
    #         log { destination(primary); flags(final); };
    #         log { destination(secondary); flags(final); };
    #         flags(destination-failover);
    #     };
    # };
    port = port_allocator()
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    primary = config.create_network_destination(
        ip="127.0.0.1", port=port, transport="tcp", time_reopen=time_reopen, health_check=health_check,
    )
    secondary = config.create_file_destination(file_name="secondary.log")
    alternatives = [
        config.create_inner_logpath(statements=[primary], flags="final"),
        config.create_inner_logpath(statements=[secondary], flags="final"),
    ]
    config.create_logpath(statements=[source, config.create_inner_logpath(statements=alternatives, flags="destination-failover")])
    return port, source, secondary


def _endpoint_line(syslog_ng_ctl, port):
    key = "tcp://127.0.0.1:{}".format(port)
    lines = [line for line in syslog_ng_ctl.endpoint("list")["stdout"].splitlines() if line.startswith("endpoint={} ".format(key))]
    return lines[0] if lines else ""


def test_liveness_health_check_fails_over_despite_an_established_connection(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port, source, secondary = _create_failover_config(
        config, port_allocator, "tcp-connect() interval(1) timeout(1) rise(1) fall(1)",
    )
    server = _LineCollector(port)
    try:
        syslog_ng.start(config)
        syslog_ng.wait_for_message_in_console_log("Syslog connection established")
        assert wait_until_true(lambda: " health-check=reachable" in _endpoint_line(syslog_ng_ctl, port))

        # the server stops accepting connections, the established one stays open
        server.stop_listening()
        syslog_ng.wait_for_message_in_console_log("Destination endpoint health check failed")
        line = _endpoint_line(syslog_ng_ctl, port)
        assert " state=unreachable observed=unreachable admin=auto connections=1 " in line
        assert " health-check=unreachable " in line

        messages = _messages("failover")
        source.write_logs(_syslog_lines(messages))
        assert len(secondary.read_until_logs(messages)) == NUM_MESSAGES
        assert not any("failover" in line for line in server.lines)
    finally:
        server.stop_listening()


def test_recovery_health_check_reconnects_before_time_reopen(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port, source, secondary = _create_failover_config(
        config, port_allocator, "tcp-connect() mode(recovery) interval(1) timeout(1) rise(1)", time_reopen=3600,
    )
    syslog_ng.start(config)
    syslog_ng.wait_for_message_in_console_log("time_reopen='3600'")

    server = _LineCollector(port)
    try:
        syslog_ng.wait_for_message_in_console_log("Syslog connection established")
        show = syslog_ng_ctl.endpoint("show", "tcp://127.0.0.1:{}".format(port))["stdout"]
        assert "health-check: tcp-connect() mode(recovery) interval(1) timeout(1) rise(1) fall(3), configured in " in show

        messages = _messages("recovered")
        source.write_logs(_syslog_lines(messages))
        assert wait_until_true(lambda: server.has_all(messages))
    finally:
        server.stop_listening()


def test_health_check_without_a_probe_uses_tcp_connect_for_network(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port, source, secondary = _create_failover_config(config, port_allocator, "interval(1) timeout(1) rise(1)")
    server = _LineCollector(port)
    try:
        syslog_ng.start(config)
        assert wait_until_true(lambda: " health-check=reachable" in _endpoint_line(syslog_ng_ctl, port))
        show = syslog_ng_ctl.endpoint("show", "tcp://127.0.0.1:{}".format(port))["stdout"]
        assert "health-check: tcp-connect() mode(liveness) interval(1) timeout(1) rise(1) fall(3), configured in " in show
    finally:
        server.stop_listening()


def test_health_check_probes_each_failover_server(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port = port_allocator()
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    # two names of the same server, so that they are separate endpoints
    destination = config.create_network_destination(
        ip="127.0.0.1", port=port, transport="tcp",
        failover='servers("localhost")', health_check="interval(1) timeout(1) rise(1)",
    )
    config.create_logpath(statements=[source, destination])
    server = _LineCollector(port)
    try:
        syslog_ng.start(config)

        def _health_checked(key):
            lines = syslog_ng_ctl.endpoint("list")["stdout"].splitlines()
            return any(line.startswith("endpoint={} ".format(key)) and " health-check=reachable" in line for line in lines)

        assert wait_until_true(lambda: _health_checked("tcp://127.0.0.1:{}".format(port)))
        assert wait_until_true(lambda: _health_checked("tcp://localhost:{}".format(port)))
    finally:
        server.stop_listening()


def test_health_check_without_a_probe_of_a_udp_destination_is_an_error(config, syslog_ng, port_allocator):
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    destination = config.create_network_destination(ip="127.0.0.1", port=port_allocator(), transport="udp", health_check="rise(1)")
    config.create_logpath(statements=[source, destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    assert syslog_ng.is_message_in_console_log("tcp-connect() needs a TCP endpoint")


@pytest.mark.parametrize(
    "driver,key_scheme", [
        ('redis(host("127.0.0.1") port({port}) command("SET" "key" "$MSG")', "redis"),
        ('mqtt(address("tcp://127.0.0.1:{port}") topic("topic")', "tcp"),
        ('riemann(server("127.0.0.1") port({port})', "tcp"),
        ('stomp(host("127.0.0.1") port({port})', "stomp"),
        ('amqp(host("127.0.0.1") port({port}) username("user") password("password")', "amqp"),
        ('smtp(host("127.0.0.1") port({port}) from("a@example.com") to("b@example.com") subject("s") body("b")', "smtp"),
    ],
)
def test_health_check_of_drivers_with_a_server_defaults_to_tcp_connect(config, syslog_ng, syslog_ng_ctl, port_allocator, driver, key_scheme):
    port = port_allocator()
    # the driver options are left open, health-check() is appended
    driver = driver.format(port=port)
    config.add_preamble(
        """
source s_generator {{ example-msg-generator(num(1) template("message")); }};
destination d_server {{ {driver} health-check(interval(1) timeout(1) rise(1))); }};
log {{ source(s_generator); destination(d_server); }};
""".format(driver=driver),
    )
    server = _ClosingServer(port)
    try:
        syslog_ng.start(config)
        key = "{}://127.0.0.1:{}".format(key_scheme, port)
        assert wait_until_true(lambda: " health-check=reachable" in _endpoint_line_of(syslog_ng_ctl, key))
        show = syslog_ng_ctl.endpoint("show", key)["stdout"]
        assert "health-check: tcp-connect() mode(liveness)" in show
    finally:
        server.stop_listening()


@pytest.mark.parametrize(
    "driver,key,probe", [
        # do not wait for the unreachable broker when stopping
        (
            'kafka(bootstrap-servers("127.0.0.1:{port}") topic("topic") flush-timeout-on-shutdown(0)',
            "kafka://127.0.0.1:{port}", "kafka-metadata()",
        ),
        ('mongodb(uri("mongodb://127.0.0.1:{port}/db") collection("collection")', "mongodb://127.0.0.1:{port}", "mongodb-ping()"),
    ],
)
def test_health_check_of_drivers_with_a_cluster_uses_their_client(config, syslog_ng, syslog_ng_ctl, port_allocator, driver, key, probe):
    # nothing listens there
    port = port_allocator()
    key = key.format(port=port)
    config.add_preamble(
        """
source s_generator {{ example-msg-generator(num(1) template("message")); }};
destination d_cluster {{ {driver} health-check(interval(2) timeout(1) rise(1) fall(1))); }};
log {{ source(s_generator); destination(d_cluster); }};
""".format(driver=driver.format(port=port)),
    )
    syslog_ng.start(config)

    assert wait_until_true(lambda: " health-check=unreachable" in _endpoint_line_of(syslog_ng_ctl, key))
    show = syslog_ng_ctl.endpoint("show", key)["stdout"]
    assert "health-check: {} mode(liveness)".format(probe) in show


def _endpoint_line_of(syslog_ng_ctl, key):
    lines = [line for line in syslog_ng_ctl.endpoint("list")["stdout"].splitlines() if line.startswith("endpoint={} ".format(key))]
    return lines[0] if lines else ""


def test_health_check_of_an_endpoint_in_two_destinations_is_an_error(config, syslog_ng, port_allocator):
    port = port_allocator()
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    first = config.create_network_destination(ip="127.0.0.1", port=port, transport="tcp", health_check="tcp-connect()")
    second = config.create_network_destination(
        ip="127.0.0.1", port=port, transport="tcp", health_check="tcp-connect()", persist_name=config.stringify("second"),
    )
    config.create_logpath(statements=[source, first, second])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    assert syslog_ng.is_message_in_console_log("the endpoint already has a health check")


def test_health_check_of_an_unsupported_destination_is_an_error(config, syslog_ng, port_allocator):
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    destination = config.create_file_destination(file_name="output.log", health_check="tcp-connect()")
    config.create_logpath(statements=[source, destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    assert syslog_ng.is_message_in_console_log("the destination has no endpoint to check")


def test_health_check_configured_twice_in_a_destination_is_a_syntax_error(config, syslog_ng, port_allocator):
    config.add_preamble(
        """
destination d_twice {{
    network("127.0.0.1" port({}) health-check(tcp-connect()) health-check(tcp-connect() rise(1)));
}};
""".format(port_allocator()),
    )
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    config.create_logpath(statements=[source, config.create_file_destination(file_name="output.log")])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    syntax_errors = Path(syslog_ng.instance_paths.get_syntax_only_stderr_path()).read_text()
    assert "Error while registering the plugin health-check in this destination" in syntax_errors
