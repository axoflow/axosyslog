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
from axosyslog_light.executors.command_executor import CommandTimeoutError
from axosyslog_light.syslog_ng.syslog_ng_paths import SyslogNgPaths
from axosyslog_light.syslog_ng_ctl.syslog_ng_ctl_executor import QueryTypes
from axosyslog_light.syslog_ng_ctl.syslog_ng_ctl_executor import SyslogNgCtlExecutor


class SyslogNgCtl(object):
    def __init__(self, instance_paths: SyslogNgPaths, syslog_ng_ctl_executor: SyslogNgCtlExecutor) -> None:
        self.__instance_name = instance_paths.get_instance_name()
        self.__syslog_ng_ctl_executor = syslog_ng_ctl_executor

    def log_level(self, level):
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="log-level",
            command=["log-level", level],
        )

    def reload(self):
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="reload",
            command=["reload"],
        )

    def stop(self, force=False):
        command = ["stop"]
        if force:
            command.append("--force")
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="stop",
            command=command,
        )

    def stats(self, reset=False):
        ctl_stats_command = self.__syslog_ng_ctl_executor.construct_ctl_stats_command(reset=reset)
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="stats",
            command=ctl_stats_command,
        )

    def stats_prometheus(self):
        ctl_stats_prometheus_command = self.__syslog_ng_ctl_executor.construct_ctl_stats_prometheus_command()
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="stats_prometheus",
            command=ctl_stats_prometheus_command,
        )

    def query(self, pattern="*", query_type=QueryTypes.QUERY_GET):
        ctl_query_command = self.__syslog_ng_ctl_executor.construct_ctl_query_command(pattern, query_type)
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="query",
            command=ctl_query_command,
        )

    def list_files(self):
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="list-files",
            command=["list-files"],
        )

    def credentials_add(self, credential, secret):
        ctl_credentials_command = self.__syslog_ng_ctl_executor.construct_ctl_credentials_command(credential, secret)
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="credentials",
            command=ctl_credentials_command,
        )

    def endpoint(self, subcommand, *args):
        return self.__syslog_ng_ctl_executor.run_command(
            self.__instance_name,
            command_short_name="endpoint_{}".format(subcommand),
            command=["endpoint", subcommand, *args],
        )

    def is_control_socket_alive(self):
        try:
            return self.stats(reset=False)["exit_code"] == 0
        except CommandTimeoutError:
            return False
