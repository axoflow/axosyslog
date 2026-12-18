#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Balazs Scheidler <balazs.scheidler@axoflow.com>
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
import re

NUM_MESSAGES = 10


def _messages(tag):
    return ["{} {:03d}".format(tag, i) for i in range(NUM_MESSAGES)]


def _syslog_lines(messages):
    return ["<13>Oct 11 22:14:15 host prog: {}".format(message) for message in messages]


def _endpoint_line(syslog_ng_ctl, key):
    result = syslog_ng_ctl.endpoint("list")
    assert result["exit_code"] == 0
    lines = [line for line in result["stdout"].splitlines() if line.startswith("endpoint={} ".format(key))]
    assert len(lines) == 1, result["stdout"]
    return lines[0]


def _create_failover_config(config, port_allocator, time_reopen=1):
    # log {
    #     source(source);
    #     log {
    #         log { destination(primary); flags(final); };
    #         log { destination(secondary); flags(final); };
    #         flags(destination-failover);
    #     };
    # };
    port = port_allocator()
    source = config.create_network_source(ip="localhost", port=port_allocator(), transport="tcp")
    primary = config.create_network_destination(ip="127.0.0.1", port=port, transport="tcp", time_reopen=time_reopen)
    secondary = config.create_file_destination(file_name="secondary.log")
    alternatives = [
        config.create_inner_logpath(statements=[primary], flags="final"),
        config.create_inner_logpath(statements=[secondary], flags="final"),
    ]
    config.create_logpath(statements=[source, config.create_inner_logpath(statements=alternatives, flags="destination-failover")])
    return "tcp://127.0.0.1:{}".format(port), source, primary, secondary


def test_disabled_endpoint_fails_over_until_enabled_even_across_reload(config, syslog_ng, syslog_ng_ctl, port_allocator):
    key, source, primary, secondary = _create_failover_config(config, port_allocator)

    primary.start_listener()
    syslog_ng.start(config)
    syslog_ng.wait_for_message_in_console_log("Syslog connection established")
    assert re.match(r"endpoint=\S+ state=reachable observed=reachable admin=auto connections=1 ", _endpoint_line(syslog_ng_ctl, key))

    assert syslog_ng_ctl.endpoint("disable", key)["exit_code"] == 0
    assert " state=unreachable observed=reachable admin=disabled " in _endpoint_line(syslog_ng_ctl, key)
    disabled_messages = _messages("disabled")
    source.write_logs(_syslog_lines(disabled_messages))
    assert len(secondary.read_until_logs(disabled_messages)) == NUM_MESSAGES

    syslog_ng.reload(config)
    assert " admin=disabled " in _endpoint_line(syslog_ng_ctl, key)
    after_reload_messages = _messages("after-reload")
    source.write_logs(_syslog_lines(after_reload_messages))
    assert len(secondary.read_until_logs(after_reload_messages)) == NUM_MESSAGES

    assert syslog_ng_ctl.endpoint("enable", key)["exit_code"] == 0
    assert " state=reachable observed=reachable admin=auto " in _endpoint_line(syslog_ng_ctl, key)
    enabled_messages = _messages("enabled")
    source.write_logs(_syslog_lines(enabled_messages))
    assert len(primary.read_until_logs(enabled_messages)) == NUM_MESSAGES


def test_forced_up_endpoint_buffers_instead_of_failing_over(config, syslog_ng, syslog_ng_ctl, port_allocator):
    key, source, primary, secondary = _create_failover_config(config, port_allocator, time_reopen=1)

    syslog_ng.start(config)
    syslog_ng.wait_for_messages_in_console_log(["time_reopen='1'", "time_reopen='1'"])
    line = _endpoint_line(syslog_ng_ctl, key)
    assert " state=unreachable observed=unreachable admin=auto connections=0 " in line
    assert line.endswith(" last-error=refused")

    assert syslog_ng_ctl.endpoint("force-up", key)["exit_code"] == 0
    buffered_messages = _messages("buffered")
    source.write_logs(_syslog_lines(buffered_messages))

    # buffered by the primary, delivered once it connects
    primary.start_listener()
    assert len(primary.read_until_logs(buffered_messages)) == NUM_MESSAGES


def test_probe_reconnects_before_time_reopen(config, syslog_ng, syslog_ng_ctl, port_allocator):
    key, _, primary, _ = _create_failover_config(config, port_allocator, time_reopen=3600)

    syslog_ng.start(config)
    syslog_ng.wait_for_message_in_console_log("time_reopen='3600'")

    primary.start_listener()
    assert syslog_ng_ctl.endpoint("probe", key)["exit_code"] == 0
    syslog_ng.wait_for_message_in_console_log("Syslog connection established")

    show = syslog_ng_ctl.endpoint("show", key)
    assert show["exit_code"] == 0
    assert "state: reachable\n" in show["stdout"]
    assert re.search(r"^destinations:\n  \S+#0 connected$", show["stdout"], re.MULTILINE), show["stdout"]


def test_unknown_endpoint_is_an_error(config, syslog_ng, syslog_ng_ctl, port_allocator):
    _create_failover_config(config, port_allocator)
    syslog_ng.start(config)

    result = syslog_ng_ctl.endpoint("disable", "tcp://127.0.0.1:1")
    assert result["exit_code"] == 1
    assert "Unknown endpoint: tcp://127.0.0.1:1" in result["stdout"]


def test_admin_overrides_survive_restarts(config, syslog_ng, syslog_ng_ctl, port_allocator):
    key, source, primary, secondary = _create_failover_config(config, port_allocator)

    syslog_ng.start(config)
    assert syslog_ng_ctl.endpoint("disable", key)["exit_code"] == 0
    syslog_ng.stop()

    syslog_ng.start(config)
    assert " admin=disabled " in _endpoint_line(syslog_ng_ctl, key)
    messages = _messages("restarted")
    source.write_logs(_syslog_lines(messages))
    assert len(secondary.read_until_logs(messages)) == NUM_MESSAGES

    assert syslog_ng_ctl.endpoint("enable", key)["exit_code"] == 0
    syslog_ng.stop()

    syslog_ng.start(config)
    assert " admin=auto " in _endpoint_line(syslog_ng_ctl, key)
