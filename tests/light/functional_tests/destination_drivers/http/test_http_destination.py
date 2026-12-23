#!/usr/bin/env python
#############################################################################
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
import pytest
from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter


OPENOBSERVE_PARTIAL_FAILURE = '{"code":200,"status":[{"name":"stream","successful":0,"failed":1,"error":"Cant parse timestamp"}]}'
OPENOBSERVE_SUCCESS = '{"code":200,"status":[{"name":"stream","successful":1,"failed":0}]}'

SPLUNK_PARTIAL_FAILURE = '{"text":"Event field cannot be blank","code":13,"invalid-event-number":0}'
SPLUNK_SUCCESS = '{"text":"Success","code":0}'


def test_http_destination_accepts_messages(config, syslog_ng, port_allocator):
    port = port_allocator()
    num_messages = 5

    generator_source = config.create_example_msg_generator_source(
        num=num_messages,
        template=config.stringify("test message"),
    )
    http_destination = config.create_http_destination(
        port=port,
        body=config.stringify("${MSG} ${UNIQID}"),
    )
    config.create_logpath(statements=[generator_source, http_destination])

    syslog_ng.start(config)

    messages = http_destination.read_logs(num_messages)
    assert len(messages) == num_messages
    assert all("test message" in msg for msg in messages)


@pytest.mark.parametrize(
    "adapter,failure_response,success_response", [
        pytest.param(
            "openobserve",
            (200, OPENOBSERVE_PARTIAL_FAILURE),
            (200, OPENOBSERVE_SUCCESS),
            id="openobserve",
        ),
        pytest.param(
            "splunk",
            (400, SPLUNK_PARTIAL_FAILURE),
            (200, SPLUNK_SUCCESS),
            id="splunk",
        ),
    ],
)
def test_http_destination_adapter_retries_on_partial_failure(
    config, syslog_ng, port_allocator, adapter, failure_response, success_response,
):
    port = port_allocator()

    generator_source = config.create_example_msg_generator_source(
        num=1,
        template=config.stringify("test message"),
    )
    http_destination = config.create_http_destination(
        port=port,
        body=config.stringify("${MSG}"),
        time_reopen=1,
        response_adapter=config.stringify(adapter),
        responses=[failure_response, success_response],
    )
    config.create_logpath(statements=[generator_source, http_destination])

    syslog_ng.start(config)

    # Expect 2 POST requests: initial attempt (failure) + retry (success)
    requests = http_destination.read_logs(2)
    assert len(requests) == 2
    assert all("test message" in r for r in requests)


BATCH_HOSTS = ["host-a", "host-b"]
MESSAGES_PER_HOST = 3


def _syslog_lines(hosts, messages_per_host):
    return [
        "<38>Sep 15 10:00:00 {} app: message\n".format(host)
        for host in hosts
        for _ in range(messages_per_host)
    ]


def test_http_destination_templated_header_flushes_on_host_change(config, syslog_ng, port_allocator):
    port = port_allocator()

    config.update_global_options(keep_hostname="yes")

    file_source = config.create_file_source(file_name="input.log")
    file_source.write_logs(_syslog_lines(BATCH_HOSTS, MESSAGES_PER_HOST))

    http_destination = config.create_http_destination(
        port=port,
        headers=[config.stringify("X-Host: ${HOST}")],
        body=config.stringify("${HOST}"),
        batch_lines=len(BATCH_HOSTS) * MESSAGES_PER_HOST,
        batch_timeout=1000,
        workers=1,
        worker_partition_key=config.stringify("${HOST}"),
    )
    config.create_logpath(statements=[file_source, http_destination])

    syslog_ng.start(config)

    requests = http_destination.read_requests(len(BATCH_HOSTS))
    assert [headers["X-Host"] for headers, _ in requests] == BATCH_HOSTS
    for headers, body in requests:
        assert body.split("\n") == [headers["X-Host"]] * MESSAGES_PER_HOST


def test_http_destination_templated_header_requires_worker_partition_key(config, syslog_ng, port_allocator):
    generator_source = config.create_example_msg_generator_source(num=1)
    http_destination = config.create_http_destination(
        port=port_allocator(),
        headers=[config.stringify("X-Host: ${HOST}")],
        body=config.stringify("${MSG}"),
        batch_lines=10,
    )
    config.create_logpath(statements=[generator_source, http_destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    assert syslog_ng.wait_for_message_in_console_log("worker-partition-key() must be set") != []


def test_http_destination_counts_refused_connection(config, syslog_ng, port_allocator):
    config.update_global_options(stats_level=1)

    unused_port = port_allocator()
    generator_source = config.create_example_msg_generator_source(num=1, template=config.stringify("test message"))
    http_destination = config.create_http_destination(
        port=port_allocator(),
        url=config.stringify("http://127.0.0.1:{}/".format(unused_port)),
        time_reopen=1,
    )
    config.create_logpath(statements=[generator_source, http_destination])

    syslog_ng.start(config)

    metric_filter = MetricFilter("syslogng_output_connection_failures_total", {"driver": "http", "reason": "connect"})
    assert wait_until_true(lambda: sum(s.value for s in config.get_prometheus_samples([metric_filter])) >= 1)


def test_http_destination_health_check_options_do_not_clash_with_its_own(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port = port_allocator()
    num_messages = 5

    generator_source = config.create_example_msg_generator_source(
        num=num_messages,
        template=config.stringify("test message"),
    )
    # timeout() means http's own option outside of health-check(), and the probe's within
    http_destination = config.create_http_destination(
        port=port,
        timeout=10,
        health_check="tcp-connect() timeout(1) interval(1) rise(1) fall(1)",
    )
    config.create_logpath(statements=[generator_source, http_destination])

    syslog_ng.start(config)

    key = "http://127.0.0.1:{}".format(port)

    def _health_checked():
        lines = syslog_ng_ctl.endpoint("list")["stdout"].splitlines()
        return any(line.startswith("endpoint={} ".format(key)) and " health-check=reachable" in line for line in lines)

    assert wait_until_true(_health_checked)
    assert len(http_destination.read_logs(num_messages)) == num_messages


def _http_endpoint_line(syslog_ng_ctl, port):
    key = "http://127.0.0.1:{}".format(port)
    lines = [line for line in syslog_ng_ctl.endpoint("list")["stdout"].splitlines() if line.startswith("endpoint={} ".format(key))]
    return lines[0] if lines else ""


def _start_http_destination_with_health_check(config, syslog_ng, port, health_check):
    generator_source = config.create_example_msg_generator_source(num=1, template=config.stringify("test message"))
    http_destination = config.create_http_destination(port=port, health_check=health_check)
    config.create_logpath(statements=[generator_source, http_destination])
    syslog_ng.start(config)
    return http_destination


def test_http_destination_health_check_defaults_to_an_http_request(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port = port_allocator()
    _start_http_destination_with_health_check(config, syslog_ng, port, "interval(1) timeout(1) rise(1)")

    assert wait_until_true(lambda: " health-check=reachable" in _http_endpoint_line(syslog_ng_ctl, port))
    show = syslog_ng_ctl.endpoint("show", "http://127.0.0.1:{}".format(port))["stdout"]
    assert 'health-check: http-request(method("GET") path("/")) mode(liveness) interval(1) timeout(1) rise(1) fall(3)' in show


def test_http_destination_health_check_with_an_unexpected_status_fails(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port = port_allocator()
    _start_http_destination_with_health_check(
        config, syslog_ng, port, 'http-request(method("POST") path("/ready") body("{}") expect(299)) interval(1) timeout(1) rise(1) fall(1)',
    )

    syslog_ng.wait_for_message_in_console_log("unexpected HTTP status")
    assert " health-check=unreachable " in _http_endpoint_line(syslog_ng_ctl, port)


def test_http_request_probe_in_a_network_destination_is_an_error(config, syslog_ng, port_allocator):
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    destination = config.create_network_destination(ip="127.0.0.1", port=port_allocator(), transport="tcp", health_check="http-request()")
    config.create_logpath(statements=[source, destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    assert syslog_ng.is_message_in_console_log("http-request() works only in http() destinations")


def test_http_destination_with_several_urls_health_checks_each(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port = port_allocator()
    dead_port = port_allocator()
    num_messages = 5

    generator_source = config.create_example_msg_generator_source(num=num_messages, template=config.stringify("test message"))
    http_destination = config.create_http_destination(
        port=port,
        url='"http://127.0.0.1:{}" "http://127.0.0.1:{}"'.format(port, dead_port),
        workers=2,
        health_check="interval(1) timeout(1) rise(1) fall(1)",
    )
    config.create_logpath(statements=[generator_source, http_destination])
    syslog_ng.start(config)

    assert wait_until_true(lambda: " health-check=reachable" in _http_endpoint_line(syslog_ng_ctl, port))
    assert wait_until_true(lambda: " health-check=unreachable" in _http_endpoint_line(syslog_ng_ctl, dead_port))
    show = syslog_ng_ctl.endpoint("show", "http://127.0.0.1:{}".format(dead_port))["stdout"]
    assert "/url1" in show

    # the target known to be down is not used
    assert len(http_destination.read_logs(num_messages)) == num_messages


def test_http_destination_with_a_templated_path_is_tracked_by_its_server(config, syslog_ng, syslog_ng_ctl, port_allocator):
    port = port_allocator()
    num_messages = 5

    generator_source = config.create_example_msg_generator_source(num=num_messages, template=config.stringify("test message"))
    http_destination = config.create_http_destination(
        port=port,
        url='"http://127.0.0.1:{}/logs/${{PROGRAM}}"'.format(port),
        worker_partition_key='"${PROGRAM}"',
        health_check="interval(1) timeout(1) rise(1)",
    )
    config.create_logpath(statements=[generator_source, http_destination])
    syslog_ng.start(config)

    assert len(http_destination.read_logs(num_messages)) == num_messages
    assert wait_until_true(lambda: " health-check=reachable" in _http_endpoint_line(syslog_ng_ctl, port))


def test_http_destination_with_several_urls_down_fails_over(config, syslog_ng, syslog_ng_ctl, port_allocator):
    # log {
    #     source(source);
    #     log {
    #         log { destination(http with two urls, nothing listening); flags(final); };
    #         log { destination(secondary); flags(final); };
    #         flags(destination-failover);
    #     };
    # };
    dead_ports = [port_allocator(), port_allocator()]
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    http_destination = config.create_http_destination(
        port=port_allocator(),
        url=" ".join('"http://127.0.0.1:{}"'.format(port) for port in dead_ports),
        workers=2,
        health_check="interval(1) timeout(1) rise(1) fall(1)",
    )
    secondary = config.create_file_destination(file_name="secondary.log")
    alternatives = [
        config.create_inner_logpath(statements=[http_destination], flags="final"),
        config.create_inner_logpath(statements=[secondary], flags="final"),
    ]
    config.create_logpath(statements=[source, config.create_inner_logpath(statements=alternatives, flags="destination-failover")])
    syslog_ng.start(config)

    for port in dead_ports:
        assert wait_until_true(lambda: " health-check=unreachable" in _http_endpoint_line(syslog_ng_ctl, port))

    num_messages = 10
    messages = ["failover {:03d}".format(i) for i in range(num_messages)]
    source.write_logs(["<13>Oct 11 22:14:15 host prog: {}".format(message) for message in messages])
    # read_until_logs() consumes the list
    assert len(secondary.read_until_logs(list(messages))) == num_messages
