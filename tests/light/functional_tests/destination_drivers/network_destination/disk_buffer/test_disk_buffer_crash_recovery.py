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
import os
import re
import struct

import pytest
from axosyslog_light.common.blocking import wait_until_true
from helper_functions import get_metric
from helper_functions import loggen_send_messages
from helper_functions import set_config_with_disk_buffer_values

BATCH_LINES = 100
FLUSHED_BATCHES = 2
# the destination pops these into a partial batch: out of the queue, into the backlog, never flushed
LEFT_IN_BACKLOG = 50
FIRST_RUN = FLUSHED_BATCHES * BATCH_LINES + LEFT_IN_BACKLOG
# after the restart this completes the batch that starts with the replayed backlog
SECOND_RUN = BATCH_LINES - LEFT_IN_BACKLOG
# the partial batch must still be in the backlog when the test kills syslog-ng, so no timer may flush it
BATCH_TIMEOUT_MSEC = 3600 * 1000

DISK_BUFFER_FILE = "./syslog-ng-00000.rqf"


def seq(number):
    return f"seq: {number:010}"


def output_events(config, result):
    return get_metric(config, "syslogng_output_events_total", labels={"result": result})


@pytest.mark.parametrize("fsync", ["no", "yes"])
def test_reliable_disk_buffer_replays_the_backlog_after_a_crash(config, syslog_ng, port_allocator, loggen, fsync):
    config.update_global_options(stats_level=2)
    network_source = config.create_network_source(ip="localhost", port=port_allocator())
    http_destination = config.create_http_destination(
        port=port_allocator(),
        body=config.stringify("${MSG}"),
        batch_lines=BATCH_LINES,
        batch_timeout=BATCH_TIMEOUT_MSEC,
        disk_buffer={"reliable": "yes", "dir": "'.'", "capacity-bytes": "1MiB", "fsync": fsync},
    )
    config.create_logpath(statements=[network_source, http_destination])

    syslog_ng.start(config)

    loggen_send_messages(loggen, network_source, number=FIRST_RUN)
    full_batches = http_destination.read_logs(FLUSHED_BATCHES)
    assert [len(body.splitlines()) for body in full_batches] == [BATCH_LINES] * FLUSHED_BATCHES

    # nothing is queued for a moment before the last messages arrive, so make sure that all of them did
    assert wait_until_true(lambda: get_metric(config, "syslogng_disk_queue_processed_events_total") == FIRST_RUN)

    # everything left the queue, the full batches were acked, the rest sits in the backlog
    assert wait_until_true(lambda: output_events(config, "delivered") == FLUSHED_BATCHES * BATCH_LINES)
    assert wait_until_true(lambda: output_events(config, "queued") == 0)

    syslog_ng.kill()

    syslog_ng.start(config)
    # the same file came back from the persist state and its header still knows about the backlog
    assert syslog_ng.wait_for_message_in_console_log(
        f"Reliable disk-buffer internal state; filename='{DISK_BUFFER_FILE}', queue_length='0', backlog_length='{LEFT_IN_BACKLOG}'",
    )

    loggen_send_messages(loggen, network_source, number=SECOND_RUN)
    body, = http_destination.read_logs(1)
    lines = body.splitlines()
    assert len(lines) == BATCH_LINES

    # the backlog is replayed first, in order, with nothing duplicated from the acked batches
    replayed, fresh = lines[:LEFT_IN_BACKLOG], lines[LEFT_IN_BACKLOG:]
    for i, line in enumerate(replayed):
        assert seq(FLUSHED_BATCHES * BATCH_LINES + i) in line
    # loggen numbers each run from 0
    for i, line in enumerate(fresh):
        assert seq(i) in line

    syslog_ng.stop()
    assert syslog_ng.is_message_in_console_log(
        f"Reliable disk-buffer state; operation='save', filename='{DISK_BUFFER_FILE}', number_of_messages='0'",
    )


def test_reliable_disk_buffer_keeps_the_messages_around_a_part_lost_in_a_power_loss(config, syslog_ng, port_allocator, loggen):
    stored, sent_after_restart = 100, 50
    _, network_source, http_destination = set_config_with_disk_buffer_values(config, port_allocator, reliable=True, capacity_bytes=1024 * 1024, front_cache_size=0)

    syslog_ng.start(config)
    loggen_send_messages(loggen, network_source, number=stored)
    assert wait_until_true(lambda: output_events(config, "queued") == stored)
    syslog_ng.kill()

    # the header reached the disk, but the end of the file did not
    os.truncate(DISK_BUFFER_FILE, os.path.getsize(DISK_BUFFER_FILE) * 6 // 10)

    syslog_ng.start(config)
    assert syslog_ng.wait_for_message_in_console_log(f"Disk-queue file is damaged, probably by a power loss, keeping the messages before the damaged part; filename='{DISK_BUFFER_FILE}'")
    kept = int(output_events(config, "queued"))
    assert 50 <= kept <= 60
    assert output_events(config, "dropped") == stored - kept

    loggen_send_messages(loggen, network_source, number=sent_after_restart)
    assert wait_until_true(lambda: output_events(config, "queued") == kept + sent_after_restart)

    http_destination.start_listener()
    received = http_destination.read_logs(kept + sent_after_restart)
    # loggen numbers each run from 0
    for line, number in zip(received, [*range(kept), *range(sent_after_restart)]):
        assert seq(number) in line

    assert wait_until_true(lambda: output_events(config, "queued") == 0)
    assert output_events(config, "dropped") == stored - kept
    assert not os.path.exists(f"{DISK_BUFFER_FILE}.corrupted")


def test_dqtool_returns_an_error_if_the_file_cannot_be_opened(dqtool):
    for command in (dqtool.cat, dqtool.info):
        result = command("./nonexistent.rqf")
        assert result["exit_code"] == 1
        assert "File not found" in result["stderr"]


def test_dqtool_relocate_returns_an_error_if_the_file_is_in_use_or_cannot_be_moved(config, syslog_ng, port_allocator, dqtool):
    set_config_with_disk_buffer_values(config, port_allocator, reliable=True, capacity_bytes=1024 * 1024, front_cache_size=0)
    persist_file = syslog_ng.instance_paths.get_persist_path()
    relocated_file = os.path.join("relocated", DISK_BUFFER_FILE)
    # the file cannot replace a directory
    os.makedirs(relocated_file)

    syslog_ng.start(config)
    persist_inode = os.stat(persist_file).st_ino
    result = dqtool.relocate(persist_file, "relocated")
    assert result["exit_code"] == 1
    assert "in use by another process" in result["stderr"]
    assert os.path.isfile(DISK_BUFFER_FILE)
    # syslog-ng would go on with the old file if it was replaced
    assert os.stat(persist_file).st_ino == persist_inode
    syslog_ng.stop()

    result = dqtool.relocate(persist_file, "relocated")
    assert result["exit_code"] == 1
    assert "Failed to move file" in result["stderr"]
    assert os.path.isfile(DISK_BUFFER_FILE)

    os.rmdir(relocated_file)
    result = dqtool.relocate(persist_file, "relocated")
    assert result["exit_code"] == 0
    assert os.path.isfile(relocated_file)
    assert not os.path.exists(DISK_BUFFER_FILE)


def test_damaged_message_is_replaced_with_a_placeholder(config, syslog_ng, port_allocator, loggen, dqtool):
    def is_expected(number, line):
        return ("A message was damaged in the disk-buffer file" if number == damaged else seq(number)) in line

    stored, damaged = 10, 3
    _, network_source, http_destination = set_config_with_disk_buffer_values(config, port_allocator, reliable=True, capacity_bytes=1024 * 1024, front_cache_size=0)

    syslog_ng.start(config)
    loggen_send_messages(loggen, network_source, number=stored)
    assert wait_until_true(lambda: output_events(config, "queued") == stored)
    syslog_ng.stop()

    # the record is in place, but its content is not
    with open(DISK_BUFFER_FILE, "r+b") as f:
        f.seek(4096)
        for _ in range(damaged):
            length, = struct.unpack(">I", f.read(4))
            f.seek(length, os.SEEK_CUR)
        f.seek(4, os.SEEK_CUR)
        f.write(bytes(8))

    result = dqtool.cat(DISK_BUFFER_FILE)
    assert result["exit_code"] == 0
    assert [is_expected(number, line) for number, line in enumerate(result["stdout"].splitlines())] == [True] * stored

    http_destination.start_listener()
    syslog_ng.start(config)
    assert [is_expected(number, line) for number, line in enumerate(http_destination.read_logs(stored))] == [True] * stored
    assert wait_until_true(lambda: output_events(config, "delivered") == stored)
    assert output_events(config, "dropped") == 0
    assert get_metric(config, "syslogng_disk_queue_damaged_events_total") == 1


def test_dqtool_recover_changes_the_file_only_if_confirmed_and_not_in_use(config, syslog_ng, port_allocator, loggen, dqtool):
    def read_file():
        with open(DISK_BUFFER_FILE, "rb") as f:
            return f.read()

    stored = 100
    _, network_source, http_destination = set_config_with_disk_buffer_values(config, port_allocator, reliable=True, capacity_bytes=1024 * 1024, front_cache_size=0)

    syslog_ng.start(config)
    loggen_send_messages(loggen, network_source, number=stored)
    assert wait_until_true(lambda: output_events(config, "queued") == stored)

    content = read_file()
    result = dqtool.recover(DISK_BUFFER_FILE, yes=True)
    assert result["exit_code"] == 1
    assert "in use by another process" in result["stderr"]
    assert read_file() == content

    syslog_ng.kill()
    os.truncate(DISK_BUFFER_FILE, os.path.getsize(DISK_BUFFER_FILE) * 6 // 10)

    content = read_file()
    for answer in ("", "\n", "n\n"):
        result = dqtool.recover(DISK_BUFFER_FILE, answer=answer)
        assert result["exit_code"] == 1
        assert "Recovery is NOT read-only" in result["stdout"]
        assert read_file() == content

    result = dqtool.recover(DISK_BUFFER_FILE, answer="y\n")
    assert result["exit_code"] == 0
    kept, lost = map(int, re.search(r"messages kept: (\d+), lost: (\d+)", result["stdout"]).groups())
    assert 50 <= kept <= 60
    assert kept + lost == stored
    assert read_file() != content

    result = dqtool.recover(DISK_BUFFER_FILE, yes=True)
    assert result["exit_code"] == 0
    assert "nothing to recover" in result["stdout"]

    # an older version may have changed the file since it was stopped cleanly
    with open(DISK_BUFFER_FILE, "r+b") as f:
        f.seek(4)
        f.write(bytes([3]))
    result = dqtool.recover(DISK_BUFFER_FILE, yes=True)
    assert result["exit_code"] == 0
    assert f"messages kept: {kept}, lost: 0" in result["stdout"]

    http_destination.start_listener()
    syslog_ng.start(config)
    for number, line in enumerate(http_destination.read_logs(kept)):
        assert seq(number) in line
    assert wait_until_true(lambda: output_events(config, "queued") == 0)
    assert output_events(config, "dropped") == 0
