#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Tamás Kosztyu <tamas.kosztyu@axoflow.com>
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
from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

NUMBER_OF_MESSAGES = 20
MESSAGES = [f"deinit-flush-{i:02}" for i in range(NUMBER_OF_MESSAGES)]


def input_events(config):
    return sum(s.value for s in config.get_prometheus_samples([MetricFilter("syslogng_input_events_total", {})]))


def test_memory_queue_is_drained_at_shutdown(config, syslog_ng, port_allocator):
    config.update_global_options(stats_level=2)
    network_source = config.create_network_source(ip="localhost", port=port_allocator())
    # throttle(1) keeps the messages in the queue while syslog-ng runs
    http_destination = config.create_http_destination(port=port_allocator(), body=config.stringify("${MSGHDR}${MSG}"), throttle=1)
    config.create_logpath(statements=[network_source, http_destination])

    syslog_ng.start(config)
    network_source.write_logs(MESSAGES)
    assert wait_until_true(lambda: input_events(config) == NUMBER_OF_MESSAGES)

    syslog_ng.stop()
    assert http_destination.read_until_logs(MESSAGES)


def test_reload_sends_the_pending_batch(config, syslog_ng, port_allocator):
    config.update_global_options(stats_level=2)
    network_source = config.create_network_source(ip="localhost", port=port_allocator())
    # the batch is neither full nor timed out by the time of the reload
    http_destination = config.create_http_destination(
        port=port_allocator(), body=config.stringify("${MSGHDR}${MSG}"),
        batch_lines=NUMBER_OF_MESSAGES * 10, batch_timeout=3600 * 1000,
    )
    config.create_logpath(statements=[network_source, http_destination])

    syslog_ng.start(config)
    network_source.write_logs(MESSAGES)
    assert wait_until_true(lambda: input_events(config) == NUMBER_OF_MESSAGES)

    syslog_ng.reload(config)
    assert http_destination.read_until_logs(MESSAGES)
