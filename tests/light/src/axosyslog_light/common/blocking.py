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
import os
import time

DEFAULT_TIMEOUT = 20  # seconds, before the factor is applied
PROCESS_TIMEOUT = 120  # seconds, before the factor is applied
POLL_FREQ = 0.050     # seconds

_timeout_factor = float(os.environ.get("LIGHT_TIMEOUT_FACTOR", 1))


def set_timeout_factor(factor):
    global _timeout_factor
    _timeout_factor = factor


def get_timeout_factor():
    return _timeout_factor


def default_timeout():
    return DEFAULT_TIMEOUT * _timeout_factor


def process_timeout():
    # The upper limit of an operation on a daemon that is alive: its start, reload and stop, and a
    # syslog-ng-ctl call. These waits end when the process ends, so the limit is only for a daemon
    # that hangs. It is generous because a start-up under load can take much longer than usual.
    return PROCESS_TIMEOUT * _timeout_factor


def resolve_timeout(timeout):
    # A wait that names no time limit asks for it when the wait starts. A default argument
    # such as timeout=DEFAULT_TIMEOUT would keep the value from import time.
    return default_timeout() if timeout is None else timeout


def wait_until_true(func, *args):
    return wait_until_true_custom(func, args)


def wait_until_true_custom(func, args=(), timeout=None, poll_freq=None):
    poll_freq = POLL_FREQ if poll_freq is None else poll_freq
    t_end = time.monotonic() + resolve_timeout(timeout)
    while True:
        result = func(*args)
        if result or time.monotonic() > t_end:
            return result
        time.sleep(poll_freq)


def wait_until_false(func, *args):
    return wait_until_false_custom(func, args)


def wait_until_false_custom(func, args=(), timeout=None):
    def negate(func, args):
        return not func(*args)
    return wait_until_true_custom(negate, (func, args), timeout=timeout)
