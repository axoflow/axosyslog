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

import pytest


def test_filterx_failure_info(syslog_ng, config):
    source = config.create_example_msg_generator_source(num=1, template='"test message"')
    fx_failure_info_enable = config.create_filterx("failure_info_enable(collect_falsy=true);")

    fx_error = config.create_filterx(r"""
        failure_info_meta({"step": "step_1"});
        a = 3;

        failure_info_meta({"step": "step_2"});
        nonexisting.key = a;
    """)
    error_path = config.create_inner_logpath(statements=[fx_error])

    fx_falsy = config.create_filterx(r"""
        failure_info_meta({"step": "falsy_block"});
        a = 4;
        a == 3;
    """)
    falsy_path = config.create_inner_logpath(statements=[fx_falsy])

    fx_failure_info_collect = config.create_filterx("$failure_info = failure_info();")
    destination = config.create_file_destination(file_name="output.log", template='"${failure_info}\n"')
    last_path = config.create_inner_logpath(statements=[fx_failure_info_collect, destination])

    config.create_logpath(statements=[source, fx_failure_info_enable, error_path, falsy_path, last_path])

    syslog_ng.start(config)

    actual_failure_info = json.loads(destination.read_log())
    assert len(actual_failure_info) == 2

    actual_error = actual_failure_info[0]
    assert actual_error["errors"] == [
        {"location": "syslog_ng_server.conf:31:21", "line": "nonexisting.key = a", "error": "No such variable: \"nonexisting\""},
    ]
    assert actual_error["meta"]["step"] == "step_2"

    actual_falsy = actual_failure_info[1]
    assert actual_falsy["errors"] == [
        {"location": "syslog_ng_server.conf:41:21", "line": "a == 3", "error": "bailing out due to a falsy expr: false"},
    ]
    assert actual_falsy["meta"]["step"] == "falsy_block"


@pytest.mark.parametrize(
    "filterx_value_type, failure_info_error", [
        ("meta.a = str_lstrip($MSG, 'cat', 'dog');", "str_lstrip(): Requires exactly one argument"),
        ("meta.a = str_replace($MSG, 'cat', 'dog');", 'repr() failed: {"a":"test message"}'),
        ("meta.a = str_rstrip($MSG, 'cat', 'dog');", "str_rstrip(): Requires exactly one argument"),
        ("meta.a = str_strip($MSG, 'cat', 'dog');", "str_strip(): Requires exactly one argument"),
        ("_ref_val = {}; meta.a = _ref_val;", 'repr() failed: {"a":{}}'),
    ], ids=[
        "filterx_type_str_lstrip",
        "filterx_type_str_replace",
        "filterx_type_str_rstrip",
        "filterx_type_str_strip",
        "filterx_type_ref",
    ],
)
def test_all_filterx_types_in_failure_info(syslog_ng, config, filterx_value_type, failure_info_error):
    input_message = "test message"
    source = config.create_example_msg_generator_source(num=1, template=f'"{input_message}"')

    fx_failure_info_enable = config.create_filterx("failure_info_enable(collect_falsy=true);")

    filterx_expr = 'meta = {}; \n'
    filterx_expr += filterx_value_type + " \n"
    filterx_expr += 'includes(meta, "mypattern"); \n'

    filterx_block = config.create_filterx(filterx_expr)
    if_block = config.create_logpath_if(if_elif_blocks=[filterx_block])

    fx_failure_info_collect = config.create_filterx("$failure_info = failure_info();")
    destination = config.create_file_destination(file_name="output.log")
    last_path = config.create_inner_logpath(statements=[fx_failure_info_collect, destination])

    config.create_logpath(statements=[source, fx_failure_info_enable, if_block, last_path])

    syslog_ng.start(config)

    assert input_message in destination.read_log()
    assert syslog_ng.wait_for_message_in_console_log(failure_info_error)


def _get_errors_of_failing_block(syslog_ng, config, failing_block):
    source = config.create_example_msg_generator_source(num=1, template='"test message"')
    fx_failure_info_enable = config.create_filterx("failure_info_enable(collect_falsy=true);")
    failing_path = config.create_inner_logpath(statements=[config.create_filterx(failing_block)])

    fx_failure_info_collect = config.create_filterx("$failure_info = failure_info();")
    destination = config.create_file_destination(file_name="output.log", template='"${failure_info}\n"')
    last_path = config.create_inner_logpath(statements=[fx_failure_info_collect, destination])

    config.create_logpath(statements=[source, fx_failure_info_enable, failing_path, last_path])

    syslog_ng.start(config)

    return [error["error"] for block in json.loads(destination.read_log()) for error in block["errors"]]


@pytest.mark.parametrize(
    "failing_statement", [
        'm = glob_match(nonexisting, other ?? "*");',
        'm = glob_match(nonexisting, string({"k":?? other}));',
        'd = {"k": 1}; m = glob_match(nonexisting, isset(d[other ?? "k"]) ? "a" : "b");',
        'm = glob_match(nonexisting, regexp_subst(other ?? "abc", "b", "x"));',
        'd = {}; m = glob_match(nonexisting, set_fields(d, overrides={"a": [other]}));',
        'm = glob_match(nonexisting, format_syslog_5424("m", host=other));',
        'm = glob_match(nonexisting, update_metric("m", labels={"k": other}));',
        'd = {}; set_fields(d, defaults={"x": [other]}).y = nonexisting;',
    ], ids=[
        "null_coalesce",
        "nullv_dict_element",
        "isset",
        "regexp_subst",
        "set_fields",
        "format_syslog_5424",
        "update_metric",
        "setattr",
    ],
)
def test_first_failure_is_kept(syslog_ng, config, failing_statement):
    errors = _get_errors_of_failing_block(syslog_ng, config, failing_statement)
    assert errors[0] == 'No such variable: "nonexisting"'
    assert all(errors)


@pytest.mark.parametrize("force_interpreter", [False, True], ids=["jit_if_available", "interpreter"])
@pytest.mark.parametrize(
    "suppressed_error", [
        "nonexisting.foo =?? null;",
        'c = format_csv({"a": "1"}, columns=["a", null]);',
        "d = {}; isset(d.a.b);",
        "d = {}; isset(d[nonexisting]);",
        "d = {}; isset(d[[1]]);",
        "m = regexp_search(nonexisting, /foo/);",
        "m = regexp_subst(5, /a/, 'b');",
        "s = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa!'; m = s =~ /^(a+)+$/;",
        "switch ($MSG) { case nonexisting: a = 1; default: a = 2; };",
        "switch (5) { case nonexisting..7: a = 1; default: a = 2; };",
        "switch (5) { case 3..nonexisting: a = 1; default: a = 2; };",
        "r = otel_resource(); set_fields(r, overrides={\"dropped_attributes_count\": [\"invalid\", 5]});",
        "key = \"\"; update_metric(key);",
    ], ids=[
        "setattr_null",
        "format_csv_invalid_column",
        "isset_missing_parent",
        "isset_missing_key_variable",
        "isset_invalid_key",
        "regexp_search",
        "regexp_subst",
        "regexp_match_limit",
        "switch_case",
        "switch_range_lower",
        "switch_range_upper",
        "set_fields",
        "update_metric_empty_key",
    ],
)
def test_suppressed_errors_are_not_in_failure_info(syslog_ng, config, suppressed_error, force_interpreter):
    if force_interpreter:
        config.filterx_jit_enabled = False

    errors = _get_errors_of_failing_block(syslog_ng, config, suppressed_error + " false;")
    assert errors == ["bailing out due to a falsy expr: false"]


@pytest.mark.parametrize(
    "failing_statement", [
        "d = {}; m = glob_match(isset(d.a.b), nonexisting);",
        "m = glob_match(regexp_search(other, /foo/), nonexisting);",
        "m = glob_match(regexp_subst(5, /a/, 'b'), nonexisting);",
        "s = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa!'; m = glob_match(s =~ /^(a+)+$/, nonexisting);",
        "switch (5) { case other: a = 1; default: b = nonexisting; };",
        "r = otel_resource(); m = glob_match(set_fields(r, overrides={\"dropped_attributes_count\": [\"invalid\", 5]}), nonexisting);",
    ], ids=[
        "isset",
        "regexp_search",
        "regexp_subst",
        "regexp_match_limit",
        "switch_case",
        "set_fields",
    ],
)
def test_errors_suppressed_before_a_failure_in_the_same_statement(syslog_ng, config, failing_statement):
    errors = _get_errors_of_failing_block(syslog_ng, config, failing_statement)
    assert errors[0] == 'No such variable: "nonexisting"'


def test_isset_keeps_the_errors_of_earlier_arguments(syslog_ng, config):
    errors = _get_errors_of_failing_block(syslog_ng, config, 'd = {}; m = glob_match(nonexisting, isset(d.p) ? d.p : "*");')
    assert errors[0] == 'No such variable: "nonexisting"'


def test_plus_assign_fails_when_the_result_cannot_be_stored(syslog_ng, config):
    errors = _get_errors_of_failing_block(syslog_ng, config, '$PRIORITY += "x";')
    assert len(errors) == 1
    assert "Macro based variable cannot be changed" in errors[0]


def test_assignment_adds_no_error_to_a_failed_right_hand_side(syslog_ng, config):
    errors = _get_errors_of_failing_block(syslog_ng, config, "b = nonexisting;")
    assert errors == ['No such variable: "nonexisting"']


@pytest.mark.parametrize(
    "suppressed_read", [
        "a =?? nonexisting;",
        "nonexisting.foo =?? null;",
    ], ids=[
        "nullv_assign",
        "setattr_null",
    ],
)
def test_variable_read_pushes_its_error_after_a_suppressed_failed_read(syslog_ng, config, suppressed_read):
    errors = _get_errors_of_failing_block(syslog_ng, config, suppressed_read + " b = nonexisting;")
    assert errors == ['No such variable: "nonexisting"']


def test_variable_stays_readable_after_a_failed_typed_read(syslog_ng, config):
    source = config.create_example_msg_generator_source(num=1)
    rewrite = config.create_rewrite_set("int('not-a-number')", value="X")
    filterx = config.create_filterx("a =?? $X.foo; $MSG = $X;")
    destination = config.create_file_destination(file_name="output.log", template='"$MSG\n"')

    config.create_logpath(statements=[source, rewrite, filterx, destination])

    syslog_ng.start(config)
    assert destination.read_log() == "not-a-number"
