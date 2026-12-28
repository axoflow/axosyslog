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
from pathlib import Path

import pytest

CONFIG = """@version: current
source s {{ example-msg-generator(num(1)); }};
destination d {{ {destination} }};
log {{ source(s); destination(d); }};
"""


@pytest.mark.parametrize(
    "destination",
    [
        'network("127.0.0.1" port({port}){disk_buffer});',
        'program("cat > /dev/null"{disk_buffer});',
        'file("output.log"{disk_buffer});',
    ],
    ids=["network", "program", "file"],
)
def test_failed_reload_with_an_unusable_disk_buffer_dir_keeps_running(config, syslog_ng, syslog_ng_ctl, port_allocator, destination):
    port = port_allocator()
    config.set_raw_config(CONFIG.format(destination=destination.format(port=port, disk_buffer="")))
    syslog_ng.start(config)
    # file() creates its writer for the first message
    syslog_ng.wait_for_message_in_console_log("Incoming generated message")

    # the directory of the new disk-buffer cannot be created under a file
    Path("not-a-dir").touch()
    disk_buffer = ' disk-buffer(dir("not-a-dir/disk-buffer") capacity-bytes(1MiB))'
    config.set_raw_config(CONFIG.format(destination=destination.format(port=port, disk_buffer=disk_buffer)))
    config.write_config(syslog_ng.instance_paths.get_config_path())
    syslog_ng_ctl.reload()

    syslog_ng.wait_for_message_in_console_log("Error initializing new configuration, reverting to old config")
    assert syslog_ng_ctl.is_control_socket_alive()
    syslog_ng.stop()
