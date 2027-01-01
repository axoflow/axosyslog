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
import subprocess

import psutil
from axosyslog_light.common.file import File

logger = logging.getLogger(__name__)


def prepare_std_outputs(stdout_path, stderr_path):
    stdout = File(stdout_path)
    stderr = File(stderr_path)
    return stdout, stderr


def prepare_printable_command(command):
    printable_command = ""
    for command_arg in command:
        printable_command += "{} ".format(str(command_arg))
    return printable_command


def prepare_executable_command(command):
    executable_command = []
    for command_arg in command:
        executable_command.append(str(command_arg))
    return executable_command


class CommandTimeoutError(Exception):
    def __init__(self, command, timeout):
        super().__init__("Command did not complete in {} seconds: {}".format(timeout, command))
        self.command = command
        self.timeout = timeout


class CommandExecutor(object):
    def __init__(self, timeout=10):
        self.__start_timeout = timeout

    def run(self, command, stdout_path, stderr_path, timeout=None, stdin_content=None):
        printable_command = prepare_printable_command(command)
        executable_command = prepare_executable_command(command)
        stdout, stderr = prepare_std_outputs(stdout_path, stderr_path)
        logger.debug("The following command will be executed:\n{}\n".format(printable_command))
        try:
            stdin = None if stdin_content is None else subprocess.PIPE
            cmd = psutil.Popen(executable_command, stdin=stdin, stdout=stdout.open(mode="w"), stderr=stderr.open(mode="w"))
            if stdin_content is not None:
                self.__write_stdin(cmd, stdin_content)
            exit_code = self.__wait_for_exit(cmd, printable_command, self.__start_timeout if timeout is None else timeout)
        finally:
            stdout.close()
            stderr.close()

        stdout_content, stderr_content = self.__process_std_outputs(stdout, stderr)
        self.__process_exit_code(printable_command, exit_code, stdout_content, stderr_content)
        return {"exit_code": exit_code, "stdout": stdout_content, "stderr": stderr_content}

    def __write_stdin(self, cmd, stdin_content):
        try:
            with cmd.stdin as stdin:
                stdin.write(stdin_content.encode())
        except BrokenPipeError:
            pass  # exited without reading it

    def __wait_for_exit(self, cmd, printable_command, timeout):
        try:
            return cmd.wait(timeout=timeout)
        except psutil.TimeoutExpired:
            cmd.kill()
            cmd.wait()
            raise CommandTimeoutError(printable_command.rstrip(), timeout) from None

    def __process_std_outputs(self, stdout, stderr):
        stdout.open("r")
        stdout_content = stdout.read()
        stdout.close()

        stderr.open("r")
        stderr_content = stderr.read()
        stderr.close()

        return stdout_content, stderr_content

    def __process_exit_code(self, command, exit_code, stdout, stderr):
        exit_code_debug_log = "\nExecuted command: {}\n\
Exit code: {}\n\
Stdout: {}\n\
Stderr: {}\n".format(command.rstrip(), exit_code, stdout.rstrip(), stderr.rstrip())
        logger.debug(exit_code_debug_log)
