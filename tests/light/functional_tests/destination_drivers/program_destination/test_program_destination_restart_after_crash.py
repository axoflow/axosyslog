#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Attila Szakacs-Bertok <attila.szakacs@axoflow.com>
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
import fcntl
import os
from pathlib import Path

from axosyslog_light.driver_io.file.file_io import FileIO

CONFIG = """@version: current
options { log-msg-size(4MiB); };
source s { file("input.log"); };
destination d {
    program("/bin/sh program.sh" template("$MSG\\n") disk-buffer(reliable(yes) dir(".") capacity-bytes(16MiB)));
};
log { source(s); destination(d); };
"""
BLOCKED_PROGRAM = "for i in $(seq 600); do [ -e stop ] && exit; sleep 1; done\n"
READING_PROGRAM = "exec cat >> output.log\n"

UNWRITTEN_LOG = "<38>Feb 11 21:27:22 testhost testprogram[9999]: unwritten message "
NEXT_LOG = "<38>Feb 11 21:27:23 testhost testprogram[9999]: next message"

DESTINATION_GOT_THE_MESSAGE = "Outgoing message"
SOURCE_SAVED_ITS_POSITION = "Last message got confirmed"


# the smallest message that blocks: syslog-ng needs many seconds for megabytes in a light run
def pipe_capacity():
    read_fd, write_fd = os.pipe()
    capacity = fcntl.fcntl(write_fd, fcntl.F_GETPIPE_SZ)
    os.close(read_fd)
    os.close(write_fd)
    return capacity


def test_program_destination_restart_after_crash(config, syslog_ng):
    config.set_raw_config(CONFIG)
    input_file = FileIO(Path("input.log"))
    program = Path("program.sh")

    # the program does not read, so a message that does not fit in the pipe stays unacked
    program.write_text(BLOCKED_PROGRAM)
    syslog_ng.start(config)
    input_file.write_message(UNWRITTEN_LOG + "x" * pipe_capacity())
    syslog_ng.wait_for_messages_in_console_log([DESTINATION_GOT_THE_MESSAGE, SOURCE_SAVED_ITS_POSITION])
    syslog_ng.kill()
    Path("stop").touch()

    program.write_text(READING_PROGRAM)
    syslog_ng.start(config)
    input_file.write_message(NEXT_LOG)

    logs = FileIO(Path("output.log")).read_number_of_messages(2)
    assert "unwritten message" in logs[0]
    assert "next message" in logs[1]
