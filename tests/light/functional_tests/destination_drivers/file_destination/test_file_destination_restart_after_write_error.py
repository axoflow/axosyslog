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
UNWRITTEN_LOG = "<38>Feb 11 21:27:22 testhost testprogram[9999]: unwritten message"
NEXT_LOG = "<38>Feb 11 21:27:23 testhost testprogram[9999]: next message"


def test_file_destination_restart_after_write_error(config, syslog_ng):
    file_source = config.create_file_source(file_name="input.log")
    file_destination = config.create_file_destination(
        file_name="output.log",
        disk_buffer={"reliable": "yes", "dir": "'.'", "capacity-bytes": "1MiB"},
    )
    config.create_logpath(statements=[file_source, file_destination])
    file_destination.get_path().symlink_to("/dev/full")

    syslog_ng.start(config)
    file_source.write_log(UNWRITTEN_LOG)
    syslog_ng.wait_for_message_in_console_log("Suspending write operation because of an I/O error")
    syslog_ng.stop()

    file_destination.get_path().unlink()
    syslog_ng.start(config)
    # file() opens the file and its disk-buffer when the first message arrives
    file_source.write_log(NEXT_LOG)

    logs = file_destination.read_logs(2)
    assert "unwritten message" in logs[0]
    assert "next message" in logs[1]
