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
from concurrent import futures

import grpc
import pytest
from axosyslog_light.common.blocking import wait_until_true

SERVING = b"\x08\x01"
NOT_SERVING = b"\x08\x02"


class _HealthServer:
    """grpc.health.v1.Health with hand-encoded messages: only the service named "ready" is SERVING"""

    def __init__(self, port):
        self.requested_services = []
        self.server = grpc.server(futures.ThreadPoolExecutor(max_workers=2))
        handler = grpc.method_handlers_generic_handler(
            "grpc.health.v1.Health",
            {"Check": grpc.unary_unary_rpc_method_handler(self._check, request_deserializer=bytes, response_serializer=bytes)},
        )
        self.server.add_generic_rpc_handlers((handler,))
        self.server.add_insecure_port("127.0.0.1:{}".format(port))
        self.server.start()

    def _check(self, request, context):
        # HealthCheckRequest { string service = 1; }
        service = request[2:].decode() if request else ""
        self.requested_services.append(service)
        return SERVING if service == "ready" else NOT_SERVING

    def stop(self):
        self.server.stop(None)


def _endpoint_line(syslog_ng_ctl, port):
    key = "grpc://127.0.0.1:{}".format(port)
    lines = [line for line in syslog_ng_ctl.endpoint("list")["stdout"].splitlines() if line.startswith("endpoint={} ".format(key))]
    return lines[0] if lines else ""


def _start_otel_destination(config, syslog_ng, port, health_check):
    generator_source = config.create_example_msg_generator_source(num=1, template=config.stringify("test message"))
    destination = config.create_opentelemetry_destination(port=port, health_check=health_check)
    config.create_logpath(statements=[generator_source, destination])
    syslog_ng.start(config)


def test_opentelemetry_destination_health_check_defaults_to_grpc_health(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port = port_allocator()
    # the opentelemetry() source has no health service, which counts as up
    receiver = config.create_opentelemetry_source(port=port)
    config.create_logpath(statements=[receiver, config.create_file_destination(file_name="output.log")])
    _start_otel_destination(config, syslog_ng, port, "interval(1) timeout(1) rise(1)")

    assert wait_until_true(lambda: " health-check=reachable" in _endpoint_line(syslog_ng_ctl, port))
    show = syslog_ng_ctl.endpoint("show", "grpc://127.0.0.1:{}".format(port))["stdout"]
    assert "health-check: grpc-health() mode(liveness) interval(1) timeout(1) rise(1) fall(3)" in show


@pytest.mark.parametrize(
    "service,expected_verdict", [
        ("ready", "reachable"),
        ("draining", "unreachable"),
    ],
)
def test_opentelemetry_destination_health_check_of_a_grpc_service(config, syslog_ng, syslog_ng_ctl, port_allocator, service, expected_verdict):
    port = port_allocator()
    server = _HealthServer(port)
    try:
        _start_otel_destination(
            config, syslog_ng, port, 'grpc-health(service("{}")) interval(1) timeout(1) rise(1) fall(1)'.format(service),
        )

        assert wait_until_true(lambda: " health-check={} ".format(expected_verdict) in _endpoint_line(syslog_ng_ctl, port) + " ")
        assert service in server.requested_services
        if expected_verdict == "unreachable":
            assert syslog_ng.is_message_in_console_log("health status NOT_SERVING")
    finally:
        server.stop()


def test_grpc_health_probe_in_an_http_destination_is_an_error(config, syslog_ng, port_allocator):
    generator_source = config.create_example_msg_generator_source(num=1, template=config.stringify("test message"))
    destination = config.create_http_destination(port=port_allocator(), health_check="grpc-health()")
    config.create_logpath(statements=[generator_source, destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    assert syslog_ng.is_message_in_console_log("grpc-health() works only in gRPC based destinations")
