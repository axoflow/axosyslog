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
import time

import pytest
from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

DELAY = 3
MESSAGES = ["first", "second", "third"]
# only the first message is kept in memory
DISK_BUFFER = {
    "reliable": "yes",
    "dir": "'.'",
    "capacity-bytes": "1MiB",
    "flow-control-window-bytes": 0,
    "front-cache-size": 1,
}


def create_config(config, port_allocator, **options):
    config.update_global_options(stats_level=2)
    source = config.create_network_source(ip="localhost", port=port_allocator(), flags="no-parse")
    destination = config.create_network_destination(
        ip="localhost", port=port_allocator(), transport="udp", template=config.stringify("${MESSAGE}"), **options,
    )
    destination.start_listener()
    config.create_logpath(statements=[source, destination])
    return source, destination


def wait_until_queued(config, number):
    queued = MetricFilter("syslogng_output_events_total", {"result": "queued"})
    assert wait_until_true(lambda: config.get_prometheus_samples([queued])[0].value == number)


@pytest.mark.parametrize("options", [{}, {"disk_buffer": DISK_BUFFER}], ids=["memory", "disk"])
def test_messages_are_sent_after_the_delay(config, syslog_ng, port_allocator, options):
    source, destination = create_config(config, port_allocator, delay=DELAY, **options)
    syslog_ng.start(config)

    start = time.monotonic()
    source.write_logs(MESSAGES)
    assert destination.read_logs(3) == MESSAGES
    assert time.monotonic() - start >= DELAY


def test_delay_of_a_threaded_destination(config, syslog_ng, port_allocator):
    source = config.create_network_source(ip="localhost", port=port_allocator(), flags="no-parse")
    destination = config.create_http_destination(port=port_allocator(), body=config.stringify("${MESSAGE}"), delay=DELAY)
    config.create_logpath(statements=[source, destination])
    syslog_ng.start(config)

    start = time.monotonic()
    source.write_logs(MESSAGES)
    assert destination.read_logs(3) == MESSAGES
    assert time.monotonic() - start >= DELAY


def test_delay_continues_after_reload_and_restart(config, syslog_ng, port_allocator):
    source, destination = create_config(config, port_allocator, delay=2 * DELAY, disk_buffer=DISK_BUFFER)
    syslog_ng.start(config)

    start = time.monotonic()
    source.write_logs(MESSAGES)
    wait_until_queued(config, 3)
    syslog_ng.reload(config)
    syslog_ng.restart(config)

    # these may have been sent already, if it took a long time to start
    assert destination.read_logs(3) == MESSAGES
    assert time.monotonic() - start >= 2 * DELAY


def test_messages_in_memory_are_sent_early_if_stopped(config, syslog_ng, port_allocator):
    source, destination = create_config(config, port_allocator, delay=3600)
    syslog_ng.start(config)

    source.write_logs(MESSAGES)
    wait_until_queued(config, 3)
    syslog_ng.reload(config)
    wait_until_queued(config, 3)

    syslog_ng.stop()
    assert destination.read_logs(3) == MESSAGES
