#!/usr/bin/env python
#############################################################################
# Copyright (c) 2025 Axoflow
# Copyright (c) 2025 László Várady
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
import json
import os
import time

import pytest
from test_filterx import create_config


def test_filterx_cache_json_file_reloads_its_content_automatically_on_write_close(syslog_ng, config):
    cache_json_file_path = "./c.json"

    source = config.create_example_msg_generator_source(num=10)
    filterx = config.create_filterx(f"""
        cached = cache_json_file("{cache_json_file_path}");
        $MSG = cached.msg;
""")
    destination = config.create_file_destination(file_name="output.log", template='"$MSG\n"')

    config.create_logpath(statements=[source, filterx, destination])

    with open(cache_json_file_path, "w") as file:
        file.write('{"msg": "orig"}')

    syslog_ng.start(config)
    assert destination.read_until_logs(["orig"])

    with open(cache_json_file_path, "w") as file:
        file.write('{"msg": "autoupdated"}')

    assert destination.read_until_logs(["autoupdated"])


def test_filterx_cache_json_file_reloads_its_content_automatically_on_atomic_write(syslog_ng, config):
    cache_json_file_path = "./c.json"
    cache_json_file_path_tmp = "./c.json.tmp"

    source = config.create_example_msg_generator_source(num=10)
    filterx = config.create_filterx(f"""
        cached = cache_json_file("{cache_json_file_path}");
        $MSG = cached.msg;
""")
    destination = config.create_file_destination(file_name="output.log", template='"$MSG\n"')

    config.create_logpath(statements=[source, filterx, destination])

    with open(cache_json_file_path, "w") as file:
        file.write('{"msg": "orig"}')

    syslog_ng.start(config)
    assert destination.read_until_logs(["orig"])

    with open(cache_json_file_path_tmp, "w") as file:
        file.write('{"msg": "atomic write"}')

    os.rename(cache_json_file_path_tmp, cache_json_file_path)

    assert destination.read_until_logs(["atomic write"])


def test_filterx_cache_json_file_reloads_its_content_when_replaced_again_within_the_same_second(syslog_ng, config):
    cache_json_file_path = "./c.json"
    cache_json_file_path_tmp = "./c.json.tmp"

    def replace_json_file(msg, mtime_ns):
        with open(cache_json_file_path_tmp, "w") as file:
            file.write(json.dumps({"msg": msg}))
        os.utime(cache_json_file_path_tmp, ns=(mtime_ns, mtime_ns))
        os.rename(cache_json_file_path_tmp, cache_json_file_path)

    source = config.create_example_msg_generator_source(num=10)
    filterx = config.create_filterx(f"""
        cached = cache_json_file("{cache_json_file_path}");
        $MSG = cached.msg;
""")
    destination = config.create_file_destination(file_name="output.log", template='"$MSG\n"')

    config.create_logpath(statements=[source, filterx, destination])

    mtime_ns = int(time.time()) * 10**9
    replace_json_file("v0", mtime_ns)

    syslog_ng.start(config)
    assert destination.read_until_logs(["v0"])

    replace_json_file("v1", mtime_ns + 10**8)
    assert destination.read_until_logs(["v1"])

    replace_json_file("v2", mtime_ns + 2 * 10**8)
    assert destination.read_until_logs(["v2"])


def test_filterx_cache_json_file_reload_with_nested_object(syslog_ng, config):
    cache_json_file_path = "./c.json"

    source = config.create_example_msg_generator_source(num=10)
    filterx = config.create_filterx(f"""
        cached = cache_json_file("{cache_json_file_path}");
        $MSG = cached.nested.msg;
""")
    destination = config.create_file_destination(file_name="output.log", template='"$MSG\n"')

    config.create_logpath(statements=[source, filterx, destination])

    with open(cache_json_file_path, "w") as file:
        file.write('{"nested": {"msg": "orig"}}')

    syslog_ng.start(config)
    assert destination.read_until_logs(["orig"])

    with open(cache_json_file_path, "w") as file:
        file.write('{"nested": {"msg": "autoupdated"}}')

    assert destination.read_until_logs(["autoupdated"])


@pytest.mark.parametrize(
    "default_value", [
        {"key": "value"},
        {"key1": "value1", "key2": "value2"},
        {"key": ["value", "value2", {"nested_key": "nested_value"}]},
    ],
)
def test_cache_json_file_no_file_default_value(config, syslog_ng, default_value):
    (file_true, file_false) = create_config(
        config, f"""
        $MSG = cache_json_file("./test.json", default_value={json.dumps(default_value)});
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == json.dumps(default_value, separators=(",", ":"))


@pytest.mark.parametrize(
    "default_value", [
        "string",
        ["list", "of", "values"],
    ],
)
def test_cache_json_file_default_value_non_dict(config, syslog_ng, default_value):
    _ = create_config(
        config, f"""
        $MSG = cache_json_file("./test.json", default_value={json.dumps(default_value)});
""",
    )
    with pytest.raises(Exception) as exec_info:
        syslog_ng.start(config)
    assert "syslog-ng config syntax error" in str(exec_info.value)
