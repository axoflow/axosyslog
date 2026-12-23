#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Attila Szakacs <attila.szakacs@axoflow.com>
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
import datetime
import time
import uuid
from pathlib import Path

import pyarrow as pa
import pytest
from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.helpers.tls.certificate_generator import generate_tls_certificates
from axosyslog_light.syslog_ng_config.__init__ import stringify
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

ARROW_FLIGHT_PATH = "test-path"

ARROW_FLIGHT_OPTIONS = {
    "path": stringify(ARROW_FLIGHT_PATH),
    "schema": '"message" STRING => $MSG',
}


def get_request_count(config, port, response_code):
    labels = {"driver": "arrow-flight", "url": f"grpc://localhost:{port}", "response_code": response_code}
    samples = config.get_prometheus_samples([MetricFilter("syslogng_output_grpc_requests_total", labels)])
    assert len(samples) == 1
    return samples[0].value


def test_arrow_flight_destination_single_message(config, syslog_ng, port_allocator):
    custom_msg = f"test message {uuid.uuid4()}"
    generator_source = config.create_example_msg_generator_source(num=1, template=stringify(custom_msg))

    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **ARROW_FLIGHT_OPTIONS)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 1)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.read_logs(ARROW_FLIGHT_PATH) == [{"message": custom_msg}]
    assert arrow_flight_destination.get_stream_count(ARROW_FLIGHT_PATH) == 1
    assert arrow_flight_destination.get_batch_count(ARROW_FLIGHT_PATH) == 1


def test_arrow_flight_destination_multiple_messages(config, syslog_ng, port_allocator):
    num_messages = 10
    custom_msg = f"test message {uuid.uuid4()}"
    generator_source = config.create_example_msg_generator_source(num=num_messages, template=stringify(custom_msg))

    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": num_messages,
        "batch-timeout": 10000,
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == num_messages
    assert arrow_flight_destination.get_stream_count(ARROW_FLIGHT_PATH) == 1
    assert arrow_flight_destination.get_batch_count(ARROW_FLIGHT_PATH) == 1


def test_arrow_flight_destination_batching(config, syslog_ng, port_allocator):
    num_messages = 9
    batch_size = 3
    custom_msg = f"test message {uuid.uuid4()}"
    config.update_global_options(stats_level=1)
    generator_source = config.create_example_msg_generator_source(num=num_messages, template=stringify(custom_msg))

    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": batch_size,
        "batch-timeout": 10000,
    }
    port = port_allocator()
    arrow_flight_destination = config.create_arrow_flight_destination(port=port, **options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == num_messages
    assert arrow_flight_destination.get_stream_count(ARROW_FLIGHT_PATH) == 1
    assert arrow_flight_destination.get_batch_count(ARROW_FLIGHT_PATH) == num_messages // batch_size
    assert get_request_count(config, port, "ok") == num_messages // batch_size


def test_arrow_flight_destination_multiple_schema_fields(config, syslog_ng, port_allocator):
    custom_msg = f"test message {uuid.uuid4()}"
    generator_source = config.create_example_msg_generator_source(num=1, template=stringify(custom_msg))

    labels_json = (
        '{'
        '"str":"hello",'
        '"int":42,'
        '"float":1.5,'
        '"bool_true":true,'
        '"bool_false":false,'
        '"null":null,'
        '"array":[1,2,3],'
        '"object":{"k":"v"}'
        '}'
    )

    options = {
        "path": stringify(ARROW_FLIGHT_PATH),
        "schema": (
            '"message" STRING => $MSG '
            '"count" INT64 => "42" '
            '"score" DOUBLE => "3.14" '
            '"flag" BOOL => "true" '
            '"ts" TIMESTAMP => "1700000000000000000" '
            f'"labels" MAP(STRING, STRING) => {stringify(labels_json)}'
        ),
        "batch-lines": 1,
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)

    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 1)
    rows = arrow_flight_destination.read_logs(ARROW_FLIGHT_PATH)
    assert len(rows) == 1
    assert rows[0]["message"] == custom_msg
    assert rows[0]["count"] == 42
    assert rows[0]["score"] == 3.14
    assert rows[0]["flag"] is True
    assert rows[0]["ts"] == datetime.datetime(2023, 11, 14, 22, 13, 20, tzinfo=datetime.timezone.utc)
    assert dict(rows[0]["labels"]) == {
        "str": "hello",
        "int": "42",
        "float": "1.5",
        "bool_true": "true",
        "bool_false": "false",
        "null": "null",
        "array": "[1,2,3]",
        "object": "{\"k\":\"v\"}",
    }
    assert arrow_flight_destination.get_stream_count(ARROW_FLIGHT_PATH) == 1
    assert arrow_flight_destination.get_batch_count(ARROW_FLIGHT_PATH) == 1


def test_arrow_flight_destination_templated_path(config, syslog_ng, port_allocator):
    msg_a = f"message-a {uuid.uuid4()}"
    msg_b = f"message-b {uuid.uuid4()}"

    generator_a = config.create_example_msg_generator_source(num=1, template=stringify(msg_a))
    generator_b = config.create_example_msg_generator_source(num=1, template=stringify(msg_b))

    rewrite_a = config.create_rewrite_set("'path-a'", value="DEST_PATH")
    rewrite_b = config.create_rewrite_set("'path-b'", value="DEST_PATH")

    options = {
        "path": '"${DEST_PATH}"',
        "schema": '"message" STRING => $MSG',
        "batch-lines": 1,
    }
    dest = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[generator_a, rewrite_a, dest])
    config.create_logpath(statements=[generator_b, rewrite_b, dest])

    dest.start_listener()
    syslog_ng.start(config)

    assert wait_until_true(lambda: dest.get_stats().get("written", 0) == 2)
    assert dest.get_stats()["dropped"] == 0
    assert dest.read_logs("path-a") == [{"message": msg_a}]
    assert dest.read_logs("path-b") == [{"message": msg_b}]
    assert dest.get_stream_count("path-a") == 1
    assert dest.get_stream_count("path-b") == 1
    assert dest.get_batch_count("path-a") == 1
    assert dest.get_batch_count("path-b") == 1


def test_arrow_flight_destination_templated_path_flush_on_key_change(config, syslog_ng, port_allocator):
    path_a = "path-a"
    path_b = "path-b"
    batch_lines = 4
    small_burst = 3
    bursts = [(path_a, small_burst), (path_b, small_burst), (path_a, small_burst), (path_b, batch_lines)]
    total_messages = sum(n for _, n in bursts)

    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        "path": '"${MSG}"',
        "schema": '"key" STRING => $MSG',
        "batch-lines": batch_lines,
        "batch-timeout": 10000,
    }
    dest = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, dest])

    dest.start_listener()
    syslog_ng.start(config)

    for path, n in bursts:
        file_source.write_logs([path] * n)

    assert wait_until_true(lambda: dest.get_stats().get("written", 0) == total_messages)
    assert dest.get_stats()["dropped"] == 0
    assert dest.get_row_count(path_a) == small_burst * 2
    assert dest.get_row_count(path_b) == small_burst + batch_lines
    assert dest.get_batch_count(path_a) == 2
    assert dest.get_batch_count(path_b) == 2
    assert dest.get_stream_count(path_a) == 2
    assert dest.get_stream_count(path_b) == 2


def test_arrow_flight_destination_custom_worker_partition_key(config, syslog_ng, port_allocator):
    path = "events"
    batch_lines = 3
    messages = ["a", "a", "b", "b", "b"]

    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        "path": stringify(path),
        "schema": '"key" STRING => $MSG',
        "batch-lines": batch_lines,
        "batch-timeout": 10000,
        "worker-partition-key": '"${MSG}"',
    }
    dest = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, dest])

    dest.start_listener()
    syslog_ng.start(config)

    file_source.write_logs(messages)

    assert wait_until_true(lambda: dest.get_stats().get("written", 0) == len(messages))
    assert dest.get_stats()["dropped"] == 0
    assert dest.get_row_count(path) == len(messages)
    # ${MSG} changing from "a" to "b" flushes [a, a]; the three "b"s then fill batch-lines.
    assert dest.get_batch_count(path) == 2
    # All batches target the same static path, so a single stream carries them.
    assert dest.get_stream_count(path) == 1


def test_arrow_flight_destination_reconnect(config, syslog_ng, port_allocator):
    custom_msg = f"test message {uuid.uuid4()}"

    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "time-reopen": 1,
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    arrow_flight_destination.close_stream_after_next_request()
    syslog_ng.start(config)

    file_source.write_log(custom_msg)
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 1)

    arrow_flight_destination.stop_listener()

    file_source.write_log(custom_msg)

    arrow_flight_destination.start_listener()
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 2)
    assert arrow_flight_destination.get_stats()["dropped"] == 0


def test_arrow_flight_destination_server_not_running(config, syslog_ng, port_allocator):
    custom_msg = f"test message {uuid.uuid4()}"
    generator_source = config.create_example_msg_generator_source(num=1, template=stringify(custom_msg))

    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **ARROW_FLIGHT_OPTIONS)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("queued", 0) == 1)
    assert arrow_flight_destination.get_stats()["written"] == 0
    assert arrow_flight_destination.get_stats()["dropped"] == 0

    arrow_flight_destination.start_listener()

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 1)
    assert arrow_flight_destination.read_logs(ARROW_FLIGHT_PATH) == [{"message": custom_msg}]
    assert arrow_flight_destination.get_stream_count(ARROW_FLIGHT_PATH) == 1
    assert arrow_flight_destination.get_batch_count(ARROW_FLIGHT_PATH) == 1


def test_arrow_flight_destination_size_metrics(config, syslog_ng, port_allocator):
    num_messages = 6
    batch_lines = 2
    num_batches = num_messages // batch_lines
    custom_msg = f"test message {uuid.uuid4()}"
    config.update_global_options(stats_level=1)
    generator_source = config.create_example_msg_generator_source(num=num_messages, template=stringify(custom_msg))

    # Per-row byte cost reported by append_value():
    #   STRING:    len(value) data bytes + 4-byte StringArray offset entry
    #   INT64:     sizeof(int64_t)
    #   DOUBLE:    sizeof(double)
    #   BOOL:      bit-packed, delta = ((length+1+7)//8) - ((length+7)//8) — 1 only on every 8th append within a batch.
    #   TIMESTAMP: sizeof(int64_t)
    # Builders reset on every flush, so the BOOL bit-packing restarts per batch.
    bool_bytes_per_batch = (batch_lines + 7) // 8
    fixed_row_bytes = (len(custom_msg) + 4) + 8 + 8 + 8  # STRING + INT64 + DOUBLE + TIMESTAMP, excluding BOOL
    expected_msg_sum = num_messages * fixed_row_bytes + num_batches * bool_bytes_per_batch

    # Per-batch IPC-encapsulated payload size returned by arrow::ipc::GetRecordBatchSize().
    # Deterministic for a fixed schema and fixed per-row byte widths: IPC flatbuffers metadata header
    # + end-of-stream marker + per-column data/offset/validity buffers (each 8-byte aligned).
    # For this 5-column schema with batch_lines=2 and the values below it lands at 528 bytes per batch.
    expected_batch_sum = 528 * num_batches

    options = {
        "path": stringify(ARROW_FLIGHT_PATH),
        "schema": (
            '"message" STRING => $MSG '
            '"count" INT64 => "42" '
            '"ratio" DOUBLE => "3.14" '
            '"flag" BOOL => "true" '
            '"ts" TIMESTAMP => "1700000000"'
        ),
        "batch-lines": batch_lines,
        "batch-timeout": 10000,
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == num_messages)

    label_filter = {"driver": "arrow-flight"}

    msg_count = config.get_prometheus_samples([MetricFilter("syslogng_output_event_size_bytes_count", label_filter)])
    assert len(msg_count) == 1
    assert msg_count[0].value == num_messages

    msg_sum = config.get_prometheus_samples([MetricFilter("syslogng_output_event_size_bytes_sum", label_filter)])
    assert len(msg_sum) == 1
    assert msg_sum[0].value == expected_msg_sum

    batch_count = config.get_prometheus_samples([MetricFilter("syslogng_output_batch_size_bytes_count", label_filter)])
    assert len(batch_count) == 1
    assert batch_count[0].value == num_batches

    batch_sum = config.get_prometheus_samples([MetricFilter("syslogng_output_batch_size_bytes_sum", label_filter)])
    assert len(batch_sum) == 1
    assert batch_sum[0].value == expected_batch_sum

    written_bytes = config.get_prometheus_samples([MetricFilter("syslogng_output_event_bytes_total", label_filter)])
    assert len(written_bytes) == 1
    assert written_bytes[0].value == expected_batch_sum


def test_arrow_flight_destination_batch_bytes(config, syslog_ng, port_allocator):
    num_messages = 10
    custom_msg = f"test message {uuid.uuid4()}"
    # Per-row byte cost for a single STRING column: len(custom_msg) + 4-byte offset entry.
    row_bytes = len(custom_msg) + 4
    # Trigger a flush every 4 rows: batch_bytes set so that the 4th row's accumulated total hits the threshold.
    rows_per_flush = 4
    batch_bytes = row_bytes * rows_per_flush
    expected_batches = num_messages // rows_per_flush + (1 if num_messages % rows_per_flush else 0)

    generator_source = config.create_example_msg_generator_source(num=num_messages, template=stringify(custom_msg))
    options = {
        "path": stringify(ARROW_FLIGHT_PATH),
        "schema": '"message" STRING => $MSG',
        "batch-bytes": batch_bytes,
        "batch-timeout": 10000,
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == num_messages
    assert arrow_flight_destination.get_batch_count(ARROW_FLIGHT_PATH) == expected_batches


def test_arrow_flight_destination_permanent_error(config, syslog_ng, port_allocator):
    num_messages = 5
    config.update_global_options(stats_level=1)
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": 1,
    }
    port = port_allocator()
    arrow_flight_destination = config.create_arrow_flight_destination(port=port, **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    arrow_flight_destination.respond_with_error(pa.ArrowInvalid("simulated permanent error"))
    syslog_ng.start(config)

    file_source.write_logs([f"message-{i}" for i in range(num_messages)])

    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("permanent error status code"))
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("dropped", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["written"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == 0
    assert get_request_count(config, port, "invalid") == num_messages
    assert get_request_count(config, port, "ok") == 0


def test_arrow_flight_destination_temporary_error(config, syslog_ng, port_allocator):
    num_messages = 5
    custom_msg = f"test message {uuid.uuid4()}"
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": 1,
        "time-reopen": 1,
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    arrow_flight_destination.respond_with_error(pa.ArrowIOError("simulated temporary error"))
    syslog_ng.start(config)

    file_source.write_logs([custom_msg] * num_messages)

    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("temporary error status code"))

    arrow_flight_destination.stop_responding_with_error()

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == num_messages


def test_arrow_flight_destination_response_action_drop(config, syslog_ng, port_allocator):
    num_messages = 5
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": 1,
        "response-action": "io-error => drop",
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    arrow_flight_destination.respond_with_error(pa.ArrowIOError("simulated temporary error"))
    syslog_ng.start(config)

    file_source.write_logs([f"message-{i}" for i in range(num_messages)])

    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("handled by response-action()"))
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("dropped", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["written"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == 0


def test_arrow_flight_destination_response_action_disconnect(config, syslog_ng, port_allocator):
    num_messages = 5
    custom_msg = f"test message {uuid.uuid4()}"
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": 1,
        "time-reopen": 1,
        "response-action": "invalid => disconnect",
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    arrow_flight_destination.respond_with_error(pa.ArrowInvalid("simulated permanent error"))
    syslog_ng.start(config)

    file_source.write_logs([custom_msg] * num_messages)

    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("handled by response-action()"))

    arrow_flight_destination.stop_responding_with_error()

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == num_messages


def test_arrow_flight_destination_response_action_retry(config, syslog_ng, port_allocator):
    num_messages = 2
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": 1,
        "time-reopen": 1,
        "retries": 2,
        "response-action": "invalid => retry",
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    arrow_flight_destination.respond_with_error(pa.ArrowInvalid("simulated permanent error"))
    syslog_ng.start(config)

    file_source.write_logs([f"message-{i}" for i in range(num_messages)])

    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("handled by response-action()"))
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("dropped", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["written"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == 0


def test_arrow_flight_destination_response_action_success(config, syslog_ng, port_allocator):
    num_messages = 5
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": 1,
        "response-action": "invalid => success",
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    arrow_flight_destination.respond_with_error(pa.ArrowInvalid("simulated permanent error"))
    syslog_ng.start(config)

    file_source.write_logs([f"message-{i}" for i in range(num_messages)])

    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("handled by response-action()"))
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == num_messages)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == 0


def test_arrow_flight_destination_idle_reconnect(config, syslog_ng, port_allocator):
    idle_reconnect_timeout = 1
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")

    options = {
        **ARROW_FLIGHT_OPTIONS,
        "batch-lines": 1,
        "idle-reconnect-timeout": idle_reconnect_timeout,
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port_allocator(), **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener()
    syslog_ng.start(config)

    file_source.write_log("first")
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 1)

    time.sleep(2 * idle_reconnect_timeout)

    file_source.write_log("second")
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 2)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == 2
    assert arrow_flight_destination.get_stream_count(ARROW_FLIGHT_PATH) == 2


def tls_file_options(**paths):
    return {"tls": {name.replace("_", "-"): stringify(str(path)) for name, path in paths.items()}}


@pytest.mark.parametrize("url_scheme, mutual", [("", False), ("grpc+tls://", True)], ids=["tls", "mutual_tls"])
def test_arrow_flight_destination_tls(config, syslog_ng, port_allocator, url_scheme, mutual):
    certs = generate_tls_certificates(Path.cwd())
    custom_msg = f"test message {uuid.uuid4()}"
    generator_source = config.create_example_msg_generator_source(num=1, template=stringify(custom_msg))

    port = port_allocator()
    tls_files = {"ca_file": certs.ca_cert}
    if mutual:
        tls_files.update({"cert_file": certs.client_cert, "key_file": certs.client_key})
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "url": stringify(f"{url_scheme}localhost:{port}"),
        "auth": tls_file_options(**tls_files),
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port, **options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener(tls_certificates=certs, verify_client=mutual)
    syslog_ng.start(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 1)
    assert arrow_flight_destination.get_stats()["dropped"] == 0
    assert arrow_flight_destination.read_logs(ARROW_FLIGHT_PATH) == [{"message": custom_msg}]


def test_arrow_flight_destination_tls_untrusted_server(config, syslog_ng, port_allocator):
    certs = generate_tls_certificates(Path.cwd())
    other_ca_dir = Path.cwd() / "other_ca"
    other_ca_dir.mkdir()
    other_certs = generate_tls_certificates(other_ca_dir)
    generator_source = config.create_example_msg_generator_source(num=1)

    port = port_allocator()
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "url": stringify(f"localhost:{port}"),
        "auth": tls_file_options(ca_file=other_certs.ca_cert),
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port, **options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    arrow_flight_destination.start_listener(tls_certificates=certs)
    syslog_ng.start(config)

    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("Ssl handshake failed"))
    assert arrow_flight_destination.get_stats()["written"] == 0
    assert arrow_flight_destination.get_stats()["queued"] == 1
    assert arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == 0


def test_arrow_flight_destination_tls_reload_replaced_file(config, syslog_ng, port_allocator):
    certs = generate_tls_certificates(Path.cwd())
    other_ca_dir = Path.cwd() / "other_ca"
    other_ca_dir.mkdir()
    ca_file = generate_tls_certificates(other_ca_dir).ca_cert
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")

    port = port_allocator()
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "url": stringify(f"localhost:{port}"),
        "auth": tls_file_options(ca_file=ca_file),
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port, **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener(tls_certificates=certs)
    syslog_ng.start(config)

    file_source.write_log("test message")
    assert wait_until_true(lambda: syslog_ng.is_message_in_console_log("Ssl handshake failed"))
    assert arrow_flight_destination.get_stats()["written"] == 0

    ca_file.write_bytes(certs.ca_cert.read_bytes())
    syslog_ng.reload(config)

    assert wait_until_true(lambda: arrow_flight_destination.get_row_count(ARROW_FLIGHT_PATH) == 1)


def test_arrow_flight_destination_tls_failed_reload(config, syslog_ng, syslog_ng_ctl, port_allocator):
    certs = generate_tls_certificates(Path.cwd())
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")

    port = port_allocator()
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "url": stringify(f"localhost:{port}"),
        "auth": tls_file_options(ca_file=certs.ca_cert),
    }
    arrow_flight_destination = config.create_arrow_flight_destination(port=port, **options)
    config.create_logpath(statements=[file_source, arrow_flight_destination])

    arrow_flight_destination.start_listener(tls_certificates=certs)
    syslog_ng.start(config)

    certs.ca_cert.write_text("")
    syslog_ng_ctl.reload()
    syslog_ng.wait_for_message_in_console_log("Error initializing new configuration, reverting to old config")

    file_source.write_log("after the failed reload")
    assert wait_until_true(lambda: arrow_flight_destination.get_stats().get("written", 0) == 1)


@pytest.mark.parametrize(
    "url, tls_files, expected_error", [
        ("grpc://localhost:1234", [], "auth(tls()) requires a grpc+tls:// url()"),
        ("localhost:1234", ["cert_file"], "cert-file() and key-file() must be set together"),
        ("localhost:1234", ["key_file"], "cert-file() and key-file() must be set together"),
        ("localhost:1234", ["ca_file"], "TLS file is empty"),
    ], ids=["plaintext_scheme", "cert_without_key", "key_without_cert", "empty_file"],
)
def test_arrow_flight_destination_tls_invalid_config(config, syslog_ng, url, tls_files, expected_error):
    for name in tls_files:
        Path(name).touch()

    generator_source = config.create_example_msg_generator_source(num=1)
    options = {
        **ARROW_FLIGHT_OPTIONS,
        "url": stringify(url),
        "auth": tls_file_options(**{name: name for name in tls_files}),
    }
    arrow_flight_destination = config.create_arrow_flight_destination(**options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    with pytest.raises(Exception, match="syslog-ng is not running"):
        syslog_ng.start(config)
    assert syslog_ng.wait_for_message_in_console_log(expected_error) != []


@pytest.mark.parametrize("ca_file", ["nonexistent.crt", ""], ids=["missing_file", "empty_path"])
def test_arrow_flight_destination_tls_missing_file(config, syslog_ng, ca_file):
    generator_source = config.create_example_msg_generator_source(num=1)
    options = {**ARROW_FLIGHT_OPTIONS, "url": stringify("localhost:1234"), "auth": tls_file_options(ca_file=ca_file)}
    arrow_flight_destination = config.create_arrow_flight_destination(**options)
    config.create_logpath(statements=[generator_source, arrow_flight_destination])

    with pytest.raises(Exception, match="syslog-ng config syntax error"):
        syslog_ng.start(config)
