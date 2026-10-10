#!/usr/bin/env python
#############################################################################
# Copyright (c) 2023 Balazs Scheidler <bazsi77@gmail.com>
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


def test_group_lines_parser(config, syslog_ng):

    traceback = """Traceback (most recent call last):
File "./lib/merge-grammar.py", line 62, in <module>
  for line in fileinput.input(openhook=fileinput.hook_encoded("utf-8")):
File "/usr/lib/python3.8/fileinput.py", line 248, in __next__
  line = self._readline()
File "/usr/lib/python3.8/fileinput.py", line 368, in _readline
  return self._readline()
ValueError: This is the exception text at the end
"""

    config.update_global_options(stats_level=1)
    file_source = config.create_file_source(file_name="input.log")
    group_lines_parser = config.create_group_lines_parser(key=config.stringify("foo"), multi_line_mode="smart", timeout=10)

    file_destination = config.create_file_destination(file_name="output.log", template=config.stringify("$(format-welf MESSAGE)\n"))
    config.create_logpath(statements=[file_source, group_lines_parser, file_destination])

    syslog_ng.start(config)
    file_source.write_logs(map(lambda line: 'python: ' + line, traceback.split('\n')))
    file_source.write_log("whatvever: the exception text at the end")
    assert file_destination.read_log().strip() == 'MESSAGE="' + traceback.strip().replace('"', "\\\"").replace('\n', '\\n') + '"'


def test_group_lines_requires_a_mode(config, syslog_ng):
    file_source = config.create_file_source(file_name="input.log")
    group_lines_parser = config.create_group_lines_parser(key=config.stringify("foo"), timeout=10)
    file_destination = config.create_file_destination(file_name="output.log")
    config.create_logpath(statements=[file_source, group_lines_parser, file_destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    stderr = Path(syslog_ng.instance_paths.get_stderr_path()).read_text()
    assert "multi-line-mode() is mandatory for the group-lines() parser" in stderr


# multi-line-timeout() is an alias of timeout()
@pytest.mark.parametrize("timeout_option", ["timeout", "multi_line_timeout"])
def test_group_is_flushed_on_timeout(config, syslog_ng, timeout_option):
    file_source = config.create_file_source(file_name="input.log", flags="no-parse")
    group_lines_parser = config.create_group_lines_parser(key=config.stringify("foo"), multi_line_mode="indented", **{timeout_option: 1})
    file_destination = config.create_file_destination(file_name="output.log", template=config.stringify("$(format-welf MESSAGE)\n"))
    config.create_logpath(statements=[file_source, group_lines_parser, file_destination])

    syslog_ng.start(config)
    file_source.write_logs(["2026-10-09 15:31:50 ERROR first", "  at com.example.First.run(First.java:1)"])

    # nothing ends the group, the timeout does; freeing the expired context must not crash at shutdown
    assert file_destination.read_log().strip() == 'MESSAGE="2026-10-09 15:31:50 ERROR first\\n  at com.example.First.run(First.java:1)"'


def test_timeout_and_multi_line_timeout_must_agree(config, syslog_ng):
    file_source = config.create_file_source(file_name="input.log")
    group_lines_parser = config.create_group_lines_parser(key=config.stringify("foo"), multi_line_mode="indented", timeout=10, multi_line_timeout=5)
    file_destination = config.create_file_destination(file_name="output.log")
    config.create_logpath(statements=[file_source, group_lines_parser, file_destination])

    with pytest.raises(Exception):
        syslog_ng.start(config)
    stderr = Path(syslog_ng.instance_paths.get_stderr_path()).read_text()
    assert "timeout() and multi-line-timeout() are aliases in the group-lines() parser" in stderr
