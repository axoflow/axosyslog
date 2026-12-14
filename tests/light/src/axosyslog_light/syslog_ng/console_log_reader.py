#!/usr/bin/env python
#############################################################################
# Copyright (c) 2015-2018 Balabit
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
import logging
import re
from collections import deque

from axosyslog_light.common.file import File
from axosyslog_light.common.file import open_file

logger = logging.getLogger(__name__)


class ConsoleLogReader(object):
    def __init__(self, instance_paths, teardown):

        self.console_log_files = {
            "stderr": {"path": instance_paths.get_stderr_path(), "file": File(instance_paths.get_stderr_path())},
            "stdout": {"path": instance_paths.get_stdout_path(), "file": File(instance_paths.get_stdout_path())},
            "syntax_only_stderr": {"path": instance_paths.get_syntax_only_stderr_path(), "file": File(instance_paths.get_syntax_only_stderr_path())},
            "syntax_only_stdout": {"path": instance_paths.get_syntax_only_stdout_path(), "file": File(instance_paths.get_syntax_only_stdout_path())},
        }
        self.__teardown = teardown
        self.__start_offset = 0
        self.__start_scan = None

    def close_all_fds(self):
        for log_info in self.console_log_files.values():
            file_obj = log_info["file"]
            if hasattr(file_obj, "close") and file_obj.is_opened():
                file_obj.close()

    def mark_start(self):
        # The daemon appends to its stderr file. Only the lines after this point belong to the run
        # that starts now.
        stderr_path = self.console_log_files["stderr"]["path"]
        self.__start_offset = stderr_path.stat().st_size if stderr_path.exists() else 0

    def has_start_message_arrived(self):
        # Reads the complete lines that the new run wrote, and does not wait for more. It uses its
        # own file handle, so the position of the console log reader does not change.
        if self.__start_scan is None:
            stderr_path = self.console_log_files["stderr"]["path"]
            if not stderr_path.exists():
                return False
            self.__start_scan = File(stderr_path)
            self.__start_scan.open("r")
            self.__start_scan.seek(self.__start_offset)
        while True:
            line = self.__start_scan.read_full_line()
            if not line:
                return False
            if "syslog-ng starting up;" in line:
                return True

    def close_start_scan(self):
        if self.__start_scan is not None:
            self.__start_scan.close()
            self.__start_scan = None

    def wait_for_start_message(self):
        syslog_ng_start_message = ["syslog-ng starting up;"]
        return self.wait_for_messages_in_console_log(syslog_ng_start_message)

    def wait_for_stop_message(self):
        syslog_ng_stop_message = ["syslog-ng shutting down"]
        return self.wait_for_messages_in_console_log(syslog_ng_stop_message)

    def wait_for_reload_message(self):
        syslog_ng_reload_messages = [
            "New configuration initialized",
            "Configuration reload request received, reloading configuration",
            "Configuration reload finished",
        ]
        return self.wait_for_messages_in_console_log(syslog_ng_reload_messages)

    def wait_for_message_in_console_log(self, expected_message):
        return self.wait_for_messages_in_console_log(self, [expected_message])

    def wait_for_messages_in_console_log(self, expected_messages):
        stderr_file = self.console_log_files["stderr"]["file"]
        if not stderr_file.is_opened():
            stderr_file.wait_for_creation()
            stderr_file.open("r")
            self.__teardown.register(stderr_file.close)
        return stderr_file.wait_for_lines(expected_messages)

    def is_message_in_console_log(self, expected_message):
        for console_log_message in self.__iterate_all_console_logs():
            if expected_message in console_log_message:
                return True
        return False

    def count_message_in_console_log(self, expected_message):
        count = 0
        for console_log_message in self.__iterate_all_console_logs():
            if expected_message in console_log_message:
                count += 1
        return count

    def check_for_unexpected_messages(self, unexpected_messages=None):
        unexpected_patterns = ["Plugin module not found", "assertion failed"]
        if unexpected_messages is not None:
            unexpected_patterns.extend(unexpected_messages)

        for unexpected_pattern in unexpected_patterns:
            for console_log_message in self.__iterate_all_console_logs():
                if re.search(unexpected_pattern, console_log_message) is not None:
                    logger.error("Found unexpected message in console log: {}".format(console_log_message))
                    raise Exception("Unexpected error log in console", console_log_message)

    def get_sanitizer_errors(self):
        stderr_path = self.console_log_files["stderr"]["path"]
        if not stderr_path.exists():
            return []
        with open_file(stderr_path, "r") as stderr_file:
            for line in stderr_file:
                if re.search(r"ERROR: (LeakSanitizer|AddressSanitizer)", line):
                    return [line.rstrip("\n")] + [remaining.rstrip("\n") for remaining in stderr_file]
        return []

    def dump_stderr(self, last_n_lines=10):
        last_lines = deque(self.__iterate_all_console_logs(), maxlen=last_n_lines)
        logger.error("\n".join(last_lines))

    def __iterate_all_console_logs(self):
        for log_info in self.console_log_files.values():
            if not log_info["path"].exists():
                logger.warning("Console log file {} does not exist".format(log_info["path"]))
                continue
            with open_file(log_info["path"], "r") as console_log_file:
                for line in console_log_file:
                    yield line.rstrip("\n")

    @staticmethod
    def handle_valgrind_log(valgrind_log_path):
        with open(valgrind_log_path, "r") as valgrind_log:
            valgrind_content = valgrind_log.read()
            assert "Invalid read" not in valgrind_content
            assert "Invalid write" not in valgrind_content
            assert "blocks are definitely lost in loss record" not in valgrind_content
            assert "Uninitialised value was created by a heap allocation" not in valgrind_content
