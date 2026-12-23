#!/usr/bin/env python
#############################################################################
# Copyright (c) 2024 Axoflow
# Copyright (c) 2024 Tamás Kosztyu <tamas.kosztyu@axoflow.com>
# Copyright (c) 2023 Balazs Scheidler <balazs.scheidler@axoflow.com>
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
from axosyslog_light.common.operations import ignore_asan_memleaks
from axosyslog_light.syslog_ng_config.renderer import render_statement


def create_config(config, filterx_expr_1, filterx_expr_2=None, msg="foobar", template="'$MSG\n'", toplevel=""):
    file_true = config.create_file_destination(file_name="dest-true.log", template=template)
    file_false = config.create_file_destination(file_name="dest-false.log", template=template)

    preamble = f"""
@version: {config.get_version()}

options {{ stats(level(1)); }};

source genmsg {{
    example-msg-generator(
        num(1)
        template("{msg}")
        values(
            "values.str" => string("string"),
            "values.bool" => boolean(true),
            "values.int" => int(5),
            "values.double" => double(32.5),
            "values.datetime" => datetime("1701350398.123000+01:00"),
            "values.list" => list("foo,bar,baz"),
            "values.null" => null(""),
            "values.bytes" => bytes("binary whatever"),
            "values.protobuf" => protobuf("this is not a valid protobuf!!"),
            "values.json" => json('{{"emb_key1": "emb_key1 value", "emb_key2": "emb_key2 value"}}'),
            "values.true_string" => string("boolean:true"),
            "values.false_string" => string("boolean:false"),
        )
    );
}};

destination dest_true {{
    {render_statement(file_true)};
}};

destination dest_false {{
    {render_statement(file_false)};
}};

{toplevel}

log {{
    source(genmsg);
    if {{
        filterx {{ {filterx_expr_1} \n}};
        {"filterx { " + filterx_expr_2 + " };" if filterx_expr_2 is not None else ""}
        destination(dest_true);
    }} else {{
        destination(dest_false);
    }};
}};
"""
    config.set_raw_config(preamble)
    return (file_true, file_false)


def test_if_condition_without_else_branch_match(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if (true) {
        $out = "matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "matched"


def test_if_condition_without_else_branch_nomatch(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if (false) {
        $out = "matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default"


def test_if_condition_no_matching_condition(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if (false) {
        $out = "matched";
    } elif (false) {
        $out = "elif-matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default"


def test_if_condition_matching_main_condition(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if (true) {
        $out = "matched";
    } elif (true) {
        $out = "elif-matched";
    } else {
        $out = "else-matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "matched"


def test_if_condition_matching_elif_condition(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if (false) {
        $out = "matched";
    } elif (true) {
        $out = "elif-matched";
    } elif (true) {
        $out = "elif2-matched";
    } else {
        $out = "else-matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "elif-matched"


def test_if_condition_matching_else_condition(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if (false) {
        $out = "matched";
    } elif (false) {
        $out = "elif-matched";
    } else {
        $out = "else-matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "else-matched"


def test_if_condition_matching_expression(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if ("foo" eq "foo") {
        $out = "matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "matched"


def test_if_condition_non_matching_expression(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if ("foo" eq "bar") {
        $out = "matched";
    };
    $MSG = $out;
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default"


def test_drop(config, syslog_ng):
    file_true = config.create_file_destination(file_name="dest-true.log", template="'$MSG\n'")
    file_false = config.create_file_destination(file_name="dest-false.log", template="'$MSG\n'")

    raw_conf = f"""
@version: {config.get_version()}

options {{ stats(level(1)); }};

source genmsg {{
    example-msg-generator(num(1) template("foo"));
    example-msg-generator(num(1) template("bar"));
}};

destination dest_true {{
    {render_statement(file_true)};
}};

destination dest_false {{
    {render_statement(file_false)};
}};

log {{
    source(genmsg);
    if {{
        filterx {{ {"if ($MSG =~ 'foo') {drop;};"} \n}};
        destination(dest_true);
    }} else {{
        destination(dest_false);
    }};
}};
"""
    config.set_raw_config(raw_conf)

    syslog_ng.start(config)

    assert "processed" in file_true.get_stats()
    assert file_true.get_stats()["processed"] == 1
    assert file_true.read_log() == 'bar'
    assert syslog_ng.wait_for_message_in_console_log("filterx rule evaluation result; result='explicitly dropped'") != []


def test_done(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        msg="foo",
        filterx_expr_1=r"""
            if ($MSG =~ 'foo') {
              declare var_wont_change = true;
              done;
              var_wont_change = false; # This will be skipped
            };
        """,
        filterx_expr_2=r"""
            $MSG = vars();
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == '{"$MESSAGE":"foo","var_wont_change":true}'


@ignore_asan_memleaks
def test_break_outside_switch(config, syslog_ng):
    _ = create_config(
        config,
        msg="foo",
        filterx_expr_1=r"""
            if ($MSG =~ 'foo') {
              declare var_wont_change = true;
              break;
              var_wont_change = false;
            };
            declare new_variable = true;
        """,
    )
    with pytest.raises(Exception) as exec_info:
        syslog_ng.start(config)
    assert "syslog-ng is not running" in str(exec_info.value)


def test_switch_right_case_is_picked_from_the_middle(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.str}) {
              case "match1":
                result = "does-not-match1";
                break;
              case "string":
                result = "that's right";
                break;

              case "match2":
                result = "does-not-match2";
                break;
              default:
                result = "does-not-match-default";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "that's right"


def test_switch_integer_case_is_picked_from_the_middle(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.int}) {
              case 1:
                result = "does-not-match1";
                break;
              case 5:
                result = "that's right";
                break;
              case 10:
                result = "does-not-match2";
                break;
              default:
                result = "does-not-match-default";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "that's right"


def test_switch_fallthrough(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.str}) {
              case "string":
                result = "that's right";
                # fallthrough
              case "match2":
                result = "fallthrough";
                break;
              default:
                result = "does-not-match-default";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "fallthrough"


def test_switch_fallthrough_twice(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.str}) {
              case "string":
                result = "that's right";
                # fallthrough
              case "match2":
                result = "fallthrough";
                # fallthrough
              default:
                result = "fallthrough2";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "fallthrough2"


def test_switch_default_case(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.str}) {
              case "match1":
                result = "does not match1";
                break;
              case "match2":
                result = "does not match2";
                break;
              default:
                result = "default-case";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default-case"


def test_switch_no_match_case_no_default_case(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            result = "no-match-no-default";
            switch (${values.str}) {
              case "match1":
                result = "does not match1";
                break;
              case "match2":
                result = "does not match2";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "no-match-no-default"


def test_switch_variable_in_case(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        msg="string",
        filterx_expr_1=r"""
            switch (${values.str}) {
              case $MSG:
                result = "that's right";
                break;
              default:
                result = "default-case";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "that's right"


# Implicitly testing optimized expression caching
@ignore_asan_memleaks
def test_switch_duplicate_literal_case(config, syslog_ng):
    _ = create_config(
        config,
        msg="string",
        filterx_expr_1=r"""
            switch (${values.str}) {
              case "string":
                result = "that's right";
                break;
              case true ? "string" : "something else":
                result = "that wants to be right again, but no bueno";
                break;
            };
            $MSG=result;
        """,
    )
    with pytest.raises(Exception) as exec_info:
        syslog_ng.start(config)
    assert "syslog-ng is not running" in str(exec_info.value)


@ignore_asan_memleaks
def test_switch_duplicate_default_case(config, syslog_ng):
    _ = create_config(
        config,
        msg="string",
        filterx_expr_1=r"""
            switch (${values.str}) {
              default:
                result = "that's right";
                break;
              default:
                result = "that wants to be right again, but no bueno";
                break;
            };
            $MSG=result;
        """,
    )
    with pytest.raises(Exception) as exec_info:
        syslog_ng.start(config)
    assert "syslog-ng is not running" in str(exec_info.value)


def test_switch_invalid_selector(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        msg="orig_msg",
        filterx_expr_1=r"""
            switch (invalid.expr) {
              case $MSG:
                result = "no-no";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_false.get_stats()["processed"] == 1
    assert "processed" not in file_true.get_stats()
    assert file_false.read_log() == "orig_msg"


def test_switch_invalid_case(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        msg="string",
        filterx_expr_1=r"""
            switch (${values.str}) {
              default:
                result = "default";
                break;
              case invalid.expr:
                result = "no-no";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default"


def test_switch_range_case_match(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.int}) {
              case 1..10:
                result = "in-range";
                break;
              default:
                result = "out-of-range";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "in-range"


def test_switch_range_case_no_match(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.int}) {
              case 10..20:
                result = "in-range";
                break;
              default:
                result = "out-of-range";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "out-of-range"


def test_switch_range_case_overlapping_first_wins(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.int}) {
              case 1..6:
                result = "first";
                break;
              case 5..10:
                result = "second";
                break;
              default:
                result = "default";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "first"


def test_switch_range_case_double(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.double}) {
              case 30.0..35.0:
                result = "in-range";
                break;
              default:
                result = "out-of-range";
                break;
            };
            $MSG=result;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "in-range"


def test_switch_break_in_nested_block(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.str}) {
              case "string":
                if (true) {
                  result = "in-if";
                  break;
                };
                result = "after-if-must-not-run";
              case "match2":
                result = "next-case-must-not-run";
                break;
              default:
                result = "default-must-not-run";
                break;
            };
            after_switch = "after-switch";
            $MSG = result + " " + after_switch;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "in-if after-switch"


def test_switch_nested_switch_break(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1=r"""
            switch (${values.str}) {
              case "string":
                switch (${values.int}) {
                  case 5:
                    if (true) {
                      result = "inner";
                      break;
                    };
                    result = "inner-after-if-must-not-run";
                  default:
                    result = "inner-default-must-not-run";
                    break;
                };
                marker = "outer-case-continued";
                break;
              case "match2":
                marker = "outer-next-case-must-not-run";
                break;
              default:
                marker = "outer-default-must-not-run";
                break;
            };
            $MSG = result + " " + marker;
        """,
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "inner outer-case-continued"


def test_if_atomic_rolls_back_a_failing_branch(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    $kept = "default";
    d = {"a": "default"};
    if atomic {
        $out = "first";
        d.a = "first";
        $dropped = "set";
        false;
    } elif atomic {
        $kept = "second";
    } else {
        $out = "else";
    };
    $MSG = $out + " " + $kept + " " + d.a;
    if (isset($dropped)) {
        $MSG = "rolled back variable leaked";
    };
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default second default"


def test_if_atomic_without_a_matching_branch_continues(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $MSG = "default";
    if atomic {
        $MSG = "first";
        false;
    } elif atomic {
        $MSG = "second";
        false;
    };
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default"


def test_if_atomic_rolls_back_direct_message_changes(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    set_pri(50);
    if atomic {
        set_pri(100);
        false;
    };
    $rolled_back = $PRI;
    if atomic {
        set_pri(101);
    };
    $MSG = string($rolled_back) + " " + string($PRI);
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "50 101"


def test_if_atomic_keeps_unsynced_in_place_changes(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    ${values.json}.emb_key1 = "changed";
    if atomic {
        x = ${values.json}.emb_key2;
    };
""", template='"${values.json}\n"',
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert '"emb_key1":"changed"' in file_true.read_log()


def test_named_body_commits_its_changes_to_the_caller(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    local = "caller";
    set_out();
    $MSG = $out + " " + declared + " " + local;
""", toplevel="""
filterx "set_out" {
    $out = "body";
    declare declared = "declared";
    local = "body";
};
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "body declared caller"


def test_named_body_is_shared_by_callers(config, syslog_ng):
    (file_true, file_false) = create_config(
        config,
        filterx_expr_1="""
    a = "a";
    append();
""",
        filterx_expr_2="""
    b = "b";
    append();
    $MSG = $out;
""",
        toplevel="""
filterx "append" {
    $out = string($out ?? "") + "x";
};
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert file_true.read_log() == "xx"


def test_named_body_failure_rolls_back_inside_if_atomic(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    $out = "default";
    if atomic {
        fails();
    } else {
        $out = $out + " else";
    };
    $MSG = $out;
""", toplevel="""
filterx "fails" {
    $out = "changed";
    false;
};
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == "default else"


def test_named_body_failure_fails_the_caller(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    fails();
""", toplevel="""
filterx "fails" {
    false;
};
""",
    )
    syslog_ng.start(config)

    assert file_false.get_stats()["processed"] == 1
    assert "processed" not in file_true.get_stats()


def test_named_body_done_returns_from_the_call(config, syslog_ng):
    (file_true, file_false) = create_config(
        config, """
    early();
    $MSG = $out + " after";
""", toplevel="""
filterx "early" {
    $out = "early";
    done;
    $out = "late";
};
""",
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert file_true.read_log() == "early after"
