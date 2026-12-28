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
import subprocess
from pathlib import Path

import pytest
from axosyslog_light.driver_io.file.file_io import FileIO

CONFIG = """@version: current
options {{ time-reopen(1); }};
source s {{ file("input.log"); }};
destination d {{ file("{output}" flush-lines(1) template("$MSG\\n")); }};
log {{ source(s); destination(d); }};
"""


@pytest.fixture
def small_filesystem():
    mount_point = Path("small-filesystem").absolute()
    mount_point.mkdir()
    if subprocess.run(["mount", "-t", "tmpfs", "-o", "size=64k", "tmpfs", mount_point]).returncode != 0:
        pytest.skip("cannot mount a tmpfs")
    yield mount_point
    # syslog-ng still has the output file open
    subprocess.run(["umount", "--lazy", mount_point], check=True)


def fill(filesystem):
    filler = filesystem / "filler"
    with filler.open("wb", buffering=0) as f:
        try:
            while True:
                f.write(b"\0" * 4096)
        except OSError:
            pass
    return filler


def test_file_destination_writes_a_message_once_after_a_write_error(config, syslog_ng, small_filesystem):
    output = small_filesystem / "output.log"
    config.set_raw_config(CONFIG.format(output=output))
    input_file = FileIO(Path("input.log"))

    # the file exists, but it has no room for the first write
    output.touch()
    filler = fill(small_filesystem)

    syslog_ng.start(config)
    input_file.write_message("<38>Feb 11 21:27:22 testhost testprogram[9999]: first message")
    syslog_ng.wait_for_message_in_console_log("Suspending write operation because of an I/O error")

    filler.unlink()
    input_file.write_message("<38>Feb 11 21:27:23 testhost testprogram[9999]: second message")

    assert FileIO(output).read_number_of_messages(2) == ["first message", "second message"]
