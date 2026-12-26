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
import re

from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter


def set_config(config, config_id, extra=""):
    config.set_raw_config(
        f"""
@version: {config.get_version()}
{f"@config-id: {config_id}" if config_id else ""}

log {{
    source {{ example-msg-generator(num(1)); }};
    {extra}
}};
""",
    )


def get_config_info(config):
    samples = config.get_prometheus_samples([MetricFilter("syslogng_config_info", {})])
    assert len(samples) == 1
    assert samples[0].value == 1
    assert re.fullmatch("[0-9a-f]{64}", samples[0].labels["hash"])
    return samples[0].labels


def test_config_info_metric_is_replaced_at_reload(config, syslog_ng):
    set_config(config, "first")
    syslog_ng.start(config)
    first = get_config_info(config)
    assert first["id"] == "first"

    set_config(config, "second")
    syslog_ng.reload(config)
    second = get_config_info(config)
    assert second["id"] == "second"
    assert second["hash"] != first["hash"]

    syslog_ng.reload(config)
    assert get_config_info(config) == second

    set_config(config, None)
    syslog_ng.reload(config)
    without_id = get_config_info(config)
    assert "id" not in without_id
    assert without_id["hash"] not in (first["hash"], second["hash"])


def test_config_info_metric_is_kept_at_failed_reload(config, syslog_ng, syslog_ng_ctl, tmp_path):
    set_config(config, "first")
    syslog_ng.start(config)
    first = get_config_info(config)

    set_config(config, "second", extra=f'filter {{ in-list("{tmp_path / "missing.list"}", value("PROGRAM")); }};')
    config.write_config(syslog_ng.instance_paths.get_config_path())
    syslog_ng_ctl.reload()
    syslog_ng.wait_for_message_in_console_log("Error initializing new configuration, reverting to old config")

    assert get_config_info(config) == first
