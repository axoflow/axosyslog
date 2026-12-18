#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 firmansyahgavine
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
"""Light (end-to-end) tests for the mqtt() source driver.

These run against a real Mosquitto broker (the mqtt_broker fixture):
messages are published with paho-mqtt and must arrive in output.log
with the expected ${MESSAGE} and ${MQTT_TOPIC}.
"""
import time
import uuid
from pathlib import Path

from axosyslog_light.common.blocking import wait_until_true_custom


# Without fetch-no-data-delay(0), one empty 1 s receive pauses the source for
# time-reopen() (60 s), longer than the tests wait for their messages.
def _mqtt_source_config(version, *, address, topic, extra=""):
    return f"""@version: {version}

source s_mqtt {{
  mqtt(
    address("{address}")
    topic("{topic}")
    qos(1)
    fetch-no-data-delay(0)
    {extra}
  );
}};

destination d_file {{
  file("output.log" template("${{MQTT_TOPIC}} ${{MESSAGE}}\\n"));
}};

log {{
  source(s_mqtt);
  destination(d_file);
}};
"""


def _output_lines():
    output = Path("output.log")
    if not output.exists():
        return []
    return output.read_text(encoding="utf-8").splitlines()


def _publish_once_after_marker(mqtt_broker, topic, payloads, expected_lines, timeout=20):
    """Publish `payloads` exactly once, after the source is subscribed.

    The source subscribes asynchronously after daemon startup, so a
    message published too early would be missed by the broker.  A
    marker message is republished until it shows up in output.log,
    which proves the subscription is active; the real payloads are
    then published exactly once, and the lines after the last marker
    must match `expected_lines` exactly, so lost or duplicated
    messages fail the test instead of being masked by republishing.
    """
    marker_line = f"{topic} marker"
    deadline = time.monotonic() + timeout
    while marker_line not in _output_lines():
        if time.monotonic() >= deadline:
            raise AssertionError(
                f"Marker {marker_line!r} never arrived in output.log, got {_output_lines()!r}.",
            )
        mqtt_broker.publish(topic, "marker")
        time.sleep(0.2)

    for payload in payloads:
        mqtt_broker.publish(topic, payload)

    def lines_after_last_marker():
        lines = _output_lines()
        last_marker = max(
            (index for index, line in enumerate(lines) if line == marker_line),
            default=-1,
        )
        return lines[last_marker + 1:]

    wait_until_true_custom(
        lambda: lines_after_last_marker() == expected_lines,
        timeout=timeout,
    )
    return lines_after_last_marker()


def test_mqtt_source_receives_published_messages(config, syslog_ng, mqtt_broker):
    topic = f"axosyslog/light/source/{uuid.uuid4().hex[:8]}"
    payloads = [f"test message {i} {uuid.uuid4().hex[:8]}" for i in range(3)]
    expected_lines = [f"{topic} {payload}" for payload in payloads]

    config.set_raw_config(
        _mqtt_source_config(config.get_version(), address=mqtt_broker.address, topic=topic),
    )
    syslog_ng.start(config)

    received = _publish_once_after_marker(mqtt_broker, topic, payloads, expected_lines)
    assert received == expected_lines

    syslog_ng.stop()


def test_mqtt_source_log_msg_size_trims_oversized_message(config, syslog_ng, mqtt_broker):
    topic = f"axosyslog/light/source/{uuid.uuid4().hex[:8]}"
    payload = "0123456789abcdef"
    expected_lines = [f"{topic} 01234567"]

    config.set_raw_config(
        _mqtt_source_config(
            config.get_version(),
            address=mqtt_broker.address,
            topic=topic,
            extra="log-msg-size(8)",
        ),
    )
    syslog_ng.start(config)

    received = _publish_once_after_marker(mqtt_broker, topic, [payload], expected_lines)
    assert received == expected_lines

    syslog_ng.stop()
