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
import pytest
from axosyslog_light.common.blocking import wait_until_true
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter

LOG_IW_SIZE = 100
INPUT_LOG = "<38>Feb 11 21:27:22 testhost testprogram[9999]: test message"


def _get_input_window_full_total(config):
    samples = config.get_prometheus_samples([MetricFilter("syslogng_input_window_full_total", {})])
    return sum(sample.value for sample in samples)


@pytest.mark.parametrize("write_error_before_reload", [False, True], ids=["without_write_error", "with_write_error"])
def test_file_destination_soft_flow_control_after_reload(config, syslog_ng, write_error_before_reload):
    config.update_global_options(stats_level=1)
    file_source = config.create_file_source(file_name="input.log", log_iw_size=LOG_IW_SIZE)
    # throttle(1) keeps the messages in the queue of the destination
    file_destination = config.create_file_destination(file_name="output.log", throttle=1)
    config.create_logpath(statements=[file_source, file_destination])

    output_path = file_destination.get_path()
    if write_error_before_reload:
        output_path.symlink_to("/dev/full")

    syslog_ng.start(config)
    file_source.write_log(INPUT_LOG)
    if write_error_before_reload:
        syslog_ng.wait_for_message_in_console_log("Suspending write operation because of an I/O error")
        output_path.unlink()
    else:
        file_destination.read_log()

    syslog_ng.reload(config)

    file_source.write_log(INPUT_LOG, counter=3 * LOG_IW_SIZE)
    assert wait_until_true(lambda: _get_input_window_full_total(config) > 0), \
        "the queued messages did not fill the window of the source"
