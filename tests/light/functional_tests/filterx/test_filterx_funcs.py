#!/usr/bin/env python
#############################################################################
# Copyright (c) 2025 Balazs Scheidler <balazs.scheidler@axoflow.com>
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
import base64
import hashlib
import json
import math
import re
import shutil
import subprocess
from pathlib import Path

import pytest
from axosyslog_light.common.file import File
from axosyslog_light.syslog_ng_config.renderer import render_statement
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter
from google.protobuf import descriptor_pb2
from google.protobuf import message_factory
from google.protobuf.message import Message

# noqa: E122


def render_filterx_exprs(expr):
    return f"filterx {{ {expr} }};"


def create_config(config, expr, msg="foobar", template="'$MSG\n'"):
    file_final = config.create_file_destination(file_name="dest-final.log", template=template)

    preamble = f"""
@version: {config.get_version()}

options {{ stats(level(1)); }};

source genmsg {{
    example-msg-generator(
        num(1)
        template("{msg.replace('"', '\\"')}")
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
            "values.sdata" => json('{{"SecureAuth@27389": {{"EventID": "90030"}}}}'),
            "values.true_string" => string("boolean:true"),
            "values.false_string" => string("boolean:false"),
        )
    );
}};

destination dest_final {{
    {render_statement(file_final)};
}};

log {{
    source(genmsg);
    {render_filterx_exprs(expr)};
    destination(dest_final);
}};
"""
    config.set_raw_config(preamble)
    return (file_final,)


def test_upper(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable="foobar";
    $HOST="hostname";
    $MSG = json();
    $MSG.literal = upper('abc');
    $MSG.variable = upper(variable);
    $MSG.host = upper($HOST);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == """{"literal":"ABC","variable":"FOOBAR","host":"HOSTNAME"}"""


def test_lower(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable="FoOBaR";
    $HOST="HoStNamE";
    $MSG = json();
    $MSG.literal = lower('AbC');
    $MSG.variable = lower(variable);
    $MSG.host = lower($HOST);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == """{"literal":"abc","variable":"foobar","host":"hostname"}"""


def test_dict_from_message_variable(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
        $MSG = dict(${values.json});
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == """{"emb_key1":"emb_key1 value","emb_key2":"emb_key2 value"}"""


def test_list_from_message_variable(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
        $MSG = list(${values.list});
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == """foo,bar,baz"""


def test_format_isodate(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    dt=strptime("2000-01-02T03:04:05.678901-07:00", "%Y-%m-%dT%H:%M:%S.%f%Z");
    $MSG = format_isodate(dt);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == """2000-01-02T03:04:05.678901-07:00"""


def test_startswith_with_various_arguments(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    foo = "foo";
    bar = "bar";
    # literal string
    if (startswith($MSG, "foo"))
    {
        result.startswith_foo1 = true;
    };
    # literal array
    if (startswith($MSG, ["foo"]))
    {
        result.startswith_foo2 = true;
    };
    # literal array, not the first element
    if (startswith($MSG, ["bar", "foo"]))
    {
        result.startswith_foo3 = true;
    };
    # non-literal
    if (startswith($MSG, foo))
    {
        result.startswith_foo4 = true;
    };
    # non-literal
    if (startswith($MSG, [bar, foo]))
    {
        result.startswith_foo4 = true;
    };
    $MSG = result;
    """, msg="fooBARbAz",
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"startswith_foo1":true,"startswith_foo2":true,"startswith_foo3":true,"startswith_foo4":true}'


def test_endswith_with_various_arguments(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    foo = "foo";
    bar = "bar";
    # literal string
    if (endswith($MSG, "foo"))
    {
        result.endswith_foo1 = true;
    };
    # literal array
    if (endswith($MSG, ["foo"]))
    {
        result.endswith_foo2 = true;
    };
    # literal array, not the first element
    if (endswith($MSG, ["bar", "foo"]))
    {
        result.endswith_foo3 = true;
    };
    # non-literal
    if (endswith($MSG, foo))
    {
        result.endswith_foo4 = true;
    };
    # non-literal
    if (endswith($MSG, [bar, foo]))
    {
        result.endswith_foo4 = true;
    };
    $MSG = result;
    """, msg="bAzBARfoo",
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"endswith_foo1":true,"endswith_foo2":true,"endswith_foo3":true,"endswith_foo4":true}'


def test_includes_with_various_arguments(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    foo = "foo";
    bar = "bar";
    # literal string
    if (includes($MSG, "foo"))
    {
        result.includes_foo1 = true;
    };
    # literal array
    if (includes($MSG, ["foo"]))
    {
        result.includes_foo2 = true;
    };
    # literal array, not the first element
    if (includes($MSG, ["bar", "foo"]))
    {
        result.includes_foo3 = true;
    };
    # non-literal
    if (includes($MSG, foo))
    {
        result.includes_foo4 = true;
    };
    # non-literal
    if (includes($MSG, [bar, foo]))
    {
        result.includes_foo4 = true;
    };
    # literal haystack, non-literal needle
    if (includes("foobar", foo))
    {
        result.includes_literal_haystack = true;
    };
    if (includes($MSG, "bAz", limit=3))
    {
        result.includes_limited3_baz = true;
    };
    if (includes($MSG, "bAz", limit=2))
    {
        result.includes_limited2_baz = true;
    };
    if (includes($MSG, "BAR", limit=6))
    {
        result.includes_limited6_bar = true;
    };
    if (includes($MSG, "foo", limit=6))
    {
        result.includes_limited6_foo = true;
    };
    $MSG = result;
    """, msg="bAzBARfoo",
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"includes_foo1":true,"includes_foo2":true,"includes_foo3":true,"includes_foo4":true,"includes_literal_haystack":true,"includes_limited3_baz":true,"includes_limited6_bar":true}'


def test_startswith_endswith_includes(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    if (startswith($MSG, ["dummy_prefix", "foo"]))
    {
        result.startswith_foo = true;
    };
    bar_var = "bar";
    if (includes($MSG, bar_var, ignorecase=true))
    {
        result.contains_bar = true;
    };
    baz_var = "baz";
    baz_list = ["dummy_suffix", baz_var];
    if (endswith($MSG, baz_list, ignorecase=true))
    {
        result.endswith_baz = true;
    };
    log_msg_value = ${values.str};
    if (includes(log_msg_value, log_msg_value))
    {
        result.works_with_message_value = true;
    };
    $MSG = json();
    $MSG = result;
    """, msg="fooBARbAz",
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"startswith_foo":true,"contains_bar":true,"endswith_baz":true,"works_with_message_value":true}'


def test_cache_json_file(config, syslog_ng, testcase_parameters):
    (file_final,) = create_config(
        config, r"""
    lookup = cache_json_file("{}/cache_json_file.json");
    $MSG = lookup.foo["foo/foo"];
    """.format(testcase_parameters.get_testcase_dir()), msg="fooBARbAz",
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == 'foo/foo_value'


def test_parse_json(config, syslog_ng, testcase_parameters):
    json_text = '{"data_map": {"key1": 1, "key2": 2}, "data_map2": {"key1": {"foo1": "value1", "bar1": 1, "baz1": 1.1}, "key2": {"foo1": "value2", "bar1": 2, "baz1": 2.2}}, "data_array": ["value1", "value2"], "data_array2": [{"foo2": "value1", "bar2": 1, "baz2": 1.1}, {"foo2": "value2", "bar2": 2, "baz2": 2.2}], "data_tuple": {"foo3": "value1", "bar3": 3}}'
    (file_final,) = create_config(
        config, r"""

    js = parse_json($MSG);
    $MSG = js.data_map.key1 == 1;
    $MSG = format_json(js);
    """, msg=json_text,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == json.dumps(json.loads(json_text), separators=(",", ":"))


def test_unset_empties_defaults_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            dict = {"foo": "", "bar": "-", "baz": "N/A", "almafa": null, "kortefa": {"a":{"s":{"d":{}}}}, "szilvafa": [[[]]]};
            defaults_dict = dict;
            unset_empties(defaults_dict, recursive=false);

            $MSG = defaults_dict;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"bar":"-","baz":"N/A","kortefa":{"a":{"s":{"d":{}}}},"szilvafa":[[[]]]}"""


def test_unset_empties_explicit_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            dict = {"foo": "", "bar": "-", "baz": "N/A", "almafa": null, "kortefa": {"a":{"s":{"d":{}}}}, "szilvafa": [[[]]]};
            explicit_dict = dict;
            unset_empties(explicit_dict, recursive=true);

            $MSG = explicit_dict;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"bar":"-","baz":"N/A"}"""


def test_unset_empties_no_defaults_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            dict = {"foo": "", "bar": "-", "baz": "N/A", "almafa": null, "kortefa": {"a":{"s":{"d":{}}}}, "szilvafa": [[[]]]};
            no_defaults_dict = dict;
            unset_empties(no_defaults_dict, targets=["n/a", "-"], recursive=true, ignorecase=true);

            $MSG = no_defaults_dict;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"foo":"","almafa":null,"kortefa":{"a":{"s":{"d":{}}}},"szilvafa":[[[]]]}"""


def test_unset_empties_target_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            dict = {"foo": "", "bar": "-", "baz": "N/A", "almafa": null, "kortefa": {"a":{"s":{"d":{}}}}, "szilvafa": [[[]]]};
            target_dict = dict;
            unset_empties(target_dict, targets=["n/a", "-", null, "", {}, []], recursive=true, ignorecase=false);

            $MSG = target_dict;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"baz":"N/A"}"""


def test_unset_empties_ignorecase_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            dict = {"foo": "", "bar": "-", "baz": "N/A", "almafa": null, "kortefa": {"a":{"s":{"d":{}}}}, "szilvafa": [[[]]]};
            ignorecase_dict = dict;
            unset_empties(ignorecase_dict, targets=["n/a", "-", null, "", {}, []], recursive=true, ignorecase=true);

            $MSG = ignorecase_dict;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{}"""


def test_unset_empties_replacement_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            dict = {"foo": "", "bar": "-", "baz": "N/A", "almafa": null, "kortefa": {"a":{"s":{"d":{}}}}, "szilvafa": [[[]]]};
            replacement_dict = dict;
            unset_empties(replacement_dict, targets=["n/a", "-", null, "", {}, []], recursive=true, ignorecase=true, replacement="do");

            $MSG = replacement_dict;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"foo":"do","bar":"do","baz":"do","almafa":"do","kortefa":{"a":{"s":{"d":"do"}}},"szilvafa":[["do"]]}"""


def test_unset_empties_defaults_list(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            list = ["", "-", "N/A", null, {"a":{"s":{"d":{}}}}, [[[]]]];
            defaults_list = list;
            unset_empties(defaults_list, recursive=false);

            $MSG = format_json(defaults_list);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""["-","N/A",{"a":{"s":{"d":{}}}},[[[]]]]"""


def test_unset_empties_explicit_list(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            list = ["", "-", "N/A", null, {"a":{"s":{"d":{}}}}, [[[]]]];
            explicit_list = list;
            unset_empties(explicit_list, recursive=true);

            $MSG = format_json(explicit_list);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""["-","N/A"]"""


def test_unset_empties_no_defaults_list(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            list = ["", "-", "N/A", null, {"a":{"s":{"d":{}}}}, [[[]]]];
            no_defaults_list = list;
            unset_empties(no_defaults_list, targets=["n/a", "-"], recursive=true, ignorecase=true);

            $MSG = format_json(no_defaults_list);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""["",null,{"a":{"s":{"d":{}}}},[[[]]]]"""


def test_unset_empties_target_list(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            list = ["", "-", "N/A", null, {"a":{"s":{"d":{}}}}, [[[]]]];
            target_list = list;
            unset_empties(target_list, targets=["n/a", "-", null, "", {}, []], recursive=true, ignorecase=false);

            $MSG = format_json(target_list);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""["N/A"]"""


def test_unset_empties_ignorecase_list(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            list = ["", "-", "N/A", null, {"a":{"s":{"d":{}}}}, [[[]]]];
            ignorecase_list = list;
            unset_empties(ignorecase_list, targets=["n/a", "-", null, "", {}, []], recursive=true, ignorecase=true);

            $MSG = format_json(ignorecase_list);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""[]"""


def test_unset_empties_replacement_list(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            list = ["", "-", "N/A", null, {"a":{"s":{"d":{}}}}, [[[]]]];
            replacement_list = list;
            unset_empties(replacement_list, targets=["n/a", "-", null, "", {}, []], recursive=true, ignorecase=true, replacement="do");

            $MSG = format_json(replacement_list);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""["do","do","do","do",{"a":{"s":{"d":"do"}}},[["do"]]]"""


def test_metrics_labels_ctor_with_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            labels = metrics_labels({
                "foo": "bar",
                "baz": {"inner_key": "inner_value"},
            });

            update_metric("test", labels=labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1

    metric_filters = [MetricFilter("syslogng_test", {"foo": "bar", "baz": '{"inner_key":"inner_value"}'})]
    samples = config.prometheus_stats_handler.get_samples(metric_filters)
    assert len(samples) == 1


def test_metrics_labels_get(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            $MSG = {};

            labels = metrics_labels();
            $MSG.empty_labels_does_not_exist = labels["empty-labels-does-not-exist"] ?? "fallback";

            labels["foo"] = "bar";
            $MSG.does_not_exist = labels["does-not-exist"] ?? "fallback";

            $MSG.exists = labels["foo"] ?? "fallback";
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"empty_labels_does_not_exist":"fallback","does_not_exist":"fallback","exists":"bar"}"""


def test_metrics_labels_duplicates(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            $MSG = {};

            labels = metrics_labels();
            labels["foo"] = "foovalue";
            labels["foo"] = "foovalue2";
            $MSG.dupes = repr(labels);
            dedup_metrics_labels(labels);
            $MSG.deduped = repr(labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"dupes":"metrics_labels('{foo=\"foovalue\",foo=\"foovalue2\"}')","deduped":"metrics_labels('{foo=\"foovalue2\"}')"}"""


def test_dedup_metrics_labels_keeps_distinct_labels(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            $MSG = {};

            labels = metrics_labels();
            labels["c"] = "1";
            labels["a"] = "2";
            labels["ab"] = "3";
            labels["a"] = "4";
            $MSG.dupes = repr(labels);
            dedup_metrics_labels(labels);
            $MSG.deduped = string(labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert json.loads(file_final.read_log()) == {
        "dupes": """metrics_labels('{c="1",a="2",ab="3",a="4"}')""",
        "deduped": """metrics_labels('{a="4",ab="3",c="1"}')""",
    }


def test_metrics_labels_dedup_empty_value_drops_label(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            $MSG = {};

            labels = metrics_labels();
            labels["foo"] = "foovalue";
            labels["foo"] = "";
            labels["bar"] = "barvalue";
            labels["bar"] = null;
            labels["baz"] = "";
            labels["baz"] = "bazvalue";
            dedup_metrics_labels(labels);
            $MSG.deduped = string(labels);

            update_metric("test_dedup_empty", labels=labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"deduped":"metrics_labels('{baz=\"bazvalue\"}')"}"""

    metric_filters = [MetricFilter("syslogng_test_dedup_empty", {"baz": "bazvalue"})]
    samples = config.prometheus_stats_handler.get_samples(metric_filters)
    assert len(samples) == 1
    assert samples[0].labels == {"baz": "bazvalue"}


def test_update_metric_dedups_metrics_labels(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            $MSG = {};

            labels = metrics_labels();
            labels["foo"] = "foovalue";
            labels["foo"] = "foovalue2";
            labels["bar"] = "barvalue";
            labels["bar"] = "";
            $MSG.dupes = repr(labels);

            update_metric("test_update_dedup", labels=labels);
            $MSG.used = repr(labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == r"""{"dupes":"metrics_labels('{foo=\"foovalue\",foo=\"foovalue2\",bar=\"barvalue\"}')","used":"metrics_labels('{foo=\"foovalue2\"}')"}"""

    metric_filters = [MetricFilter("syslogng_test_update_dedup", {"foo": "foovalue2"})]
    samples = config.prometheus_stats_handler.get_samples(metric_filters)
    assert len(samples) == 1
    assert samples[0].labels == {"foo": "foovalue2"}


def test_update_metric_with_temporary_metrics_labels(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            d = {"foo": "foovalue", "bar": "barvalue"};
            update_metric("test_temporary_labels", labels=metrics_labels(d));
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1

    metric_filters = [MetricFilter("syslogng_test_temporary_labels", {"foo": "foovalue"})]
    samples = config.prometheus_stats_handler.get_samples(metric_filters)
    assert len(samples) == 1
    assert samples[0].labels == {"bar": "barvalue", "foo": "foovalue"}


def test_metrics_labels_empty_value_and_null_value(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            labels = metrics_labels({
                "foo": "bar",
                "empty_from_ctor": "",
                "null_from_ctor": null,
            });
            labels["empty_from_set_subscript"] = "";
            labels["null_from_set_subscript"] = null;

            update_metric("test", labels=labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1

    metric_filters = [MetricFilter("syslogng_test", {"foo": "bar"})]
    samples = config.prometheus_stats_handler.get_samples(metric_filters)
    assert len(samples) == 1
    assert samples[0].labels == {"foo": "bar"}


def test_update_metric_labels_keep_nul_bytes(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            # foo\0one, foo\0two
            one = string(hex_decode("666f6f006f6e65"));
            two = string(hex_decode("666f6f0074776f"));

            update_metric("test_nul", labels={"a": one});
            update_metric("test_nul", labels={"a": two});
            update_metric("test_nul", labels=metrics_labels({"a": one}));
            labels = json({"a": two});
            update_metric("test_nul", labels=labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1

    samples = config.prometheus_stats_handler.get_samples([MetricFilter("syslogng_test_nul", {})])
    assert sorted((sample.labels["a"], sample.value) for sample in samples) == [(r"foo\x00one", 2), (r"foo\x00two", 2)]


def test_adding_an_object_to_itself(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            $MSG = {};

            list = [1, 2];
            list += list;
            $MSG.list = list;

            dict = {"foo": 1};
            dict += dict;
            $MSG.dict = dict;

            array = otel_array([1, 2]);
            array += array;
            $MSG.array_len = len(array);

            labels = metrics_labels({"foo": "bar"});
            labels += labels;
            dedup_metrics_labels(labels);
            $MSG.labels = string(labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert json.loads(file_final.read_log()) == {
        "list": [1, 2, 1, 2],
        "dict": {"foo": 1},
        "array_len": 4,
        "labels": """metrics_labels('{foo="bar"}')""",
    }


def test_metrics_labels_inplace_addition(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            labels = metrics_labels({
                "foo": "bar",
                "empty_from_ctor": "",
                "null_from_ctor": null,
            });

            labels += {
                "empty_from_set_subscript": "",
                "null_from_set_subscript": null,
                "meg": "valami",
            };

            update_metric("test", labels=labels);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1

    metric_filters = [MetricFilter("syslogng_test", {"foo": "bar"})]
    samples = config.prometheus_stats_handler.get_samples(metric_filters)
    assert len(samples) == 1
    assert samples[0].labels == {"foo": "bar", "meg": "valami"}


def test_set_fields(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = {
        "foo": "foo_exists",
        "bar": "bar_exists",
        "bax": "to-be-replaced",
        "bax2": "to-be-replaced",
    };
    set_fields(
        $MSG,
        overrides={
            "foo": [invalid_expr, "foo_override"],
            "baz": "baz_override",
            "almafa": [invalid_expr_1, null],  # Should not have any effect, as there is no valid expr or non-null here.
        },
        defaults={
            "foo": [invalid_expr, "foo_default"],  # Should not have any effect, "foo" is handled by overrides.
            "bar": "bar_default",  # Should not have any effect, "bar" already has value in the dict.
            "almafa": "almafa_default",
            "kortefa": [invalid_expr_1, null],  # Should not have any effect, as there is no valid expr or non-null here.
        },
        replacements={
            "bax": "",
            "bax2": [invalid_expr, null, "non-null"],
        }
    );
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"foo":"foo_override","bar":"bar_exists","bax":"","bax2":"non-null","baz":"baz_override","almafa":"almafa_default"}'


def test_set_fields_falls_back_when_the_target_rejects_a_value(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    r = otel_resource();
    set_fields(r, overrides={"dropped_attributes_count": ["invalid", 5]});
    $MSG = r.dropped_attributes_count;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == "5"


def compile_protobuf_schema(testcase_dir: Path, schema_file_path: Path) -> Path:
    descriptor_set_path = testcase_dir / "schema.pb"
    subprocess.run(
        [
            "protoc",
            f"--proto_path={testcase_dir}",
            f"--descriptor_set_out={descriptor_set_path}",
            str(schema_file_path),
        ],
        check=True,
    )
    return descriptor_set_path


def load_protobuf_data(testcase_dir: Path, schema_file_path: Path, protobuf_data: bytes) -> Message:
    descriptor_set_path = compile_protobuf_schema(testcase_dir, schema_file_path)

    with open(descriptor_set_path, "rb") as f:
        descriptor_set = descriptor_pb2.FileDescriptorSet()
        descriptor_set.ParseFromString(f.read())

    file_descriptor = descriptor_set.file[0]
    factory = message_factory.MessageFactory()
    message_descriptor = factory.pool.AddSerializedFile(file_descriptor.SerializeToString())
    TestMessage = message_factory.GetMessageClass(message_descriptor.message_types_by_name["TestMessage"])

    return TestMessage.FromString(protobuf_data)


@pytest.mark.skipif(shutil.which("protoc") is None, reason="protoc binary is not available")
def test_protobuf_message(testcase_dir, config, syslog_ng):
    schema_file_path = testcase_dir / "schema.proto"
    schema_file = File(schema_file_path)
    schema_file.write_content_and_close("""
    syntax = "proto3";

    message TestMessage {
        message InnerMessage {
            string inner_field = 1;
            sint64 inner_sint64_field = 2;
        }

        string string_field = 1;
        bytes bytes_field = 2;
        fixed32 fixed32_field = 3;
        fixed64 fixed64_field = 4;
        sfixed32 sfixed32_field = 5;
        sfixed64 sfixed64_field = 6;
        sint32 sint32_field = 7;
        sint64 sint64_field = 8;
        uint32 uint32_field = 9;
        uint64 uint64_field = 10;
        double double_field = 11;
        float float_field = 12;
        bool bool_field = 13;
        map<string, string> map_string_string_field = 14;
        InnerMessage inner_message_field = 15;

        repeated string repeated_string_field = 16;
        repeated bytes repeated_bytes_field = 17;
        repeated fixed32 repeated_fixed32_field = 18;
        repeated fixed64 repeated_fixed64_field = 19;
        repeated sfixed32 repeated_sfixed32_field = 20;
        repeated sfixed64 repeated_sfixed64_field = 21;
        repeated sint32 repeated_sint32_field = 22;
        repeated sint64 repeated_sint64_field = 23;
        repeated uint32 repeated_uint32_field = 24;
        repeated uint64 repeated_uint64_field = 25;
        repeated double repeated_double_field = 26;
        repeated float repeated_float_field = 27;
        repeated bool repeated_bool_field = 28;
        repeated InnerMessage repeated_inner_message_field = 29;
    }
    """)

    (file_final,) = create_config(
        config, r"""
    dict = {
        "string_field": "foo",
        "bytes_field": bytes("\x01\x02\x03\x04\x05"),
        "fixed32_field": 2147483647,
        "fixed64_field": 9223372036854775807,
        "sfixed32_field": -2147483648,
        "sfixed64_field": -9223372036854775808,
        "sint32_field": -2147483648,
        "sint64_field": -9223372036854775808,
        "uint32_field": 4294967295,
        "uint64_field": 9223372036854775807,
        "double_field": 17976931348623157.123456,
        "float_field": 123.456,
        "bool_field": true,
        "map_string_string_field": {"key1": "value1", "key2": "value2"},
        "inner_message_field": {
            "inner_field": "inner_value",
            "inner_sint64_field": -9223372036854775808,
        },

        "repeated_string_field": ["item1", "item2", "item3"],
        "repeated_bytes_field": [bytes("\x01\x02"), bytes("\x03\x04")],
        "repeated_fixed32_field": [1, 2, 3],
        "repeated_fixed64_field": [4, 5, 6],
        "repeated_sfixed32_field": [-1, -2, -3],
        "repeated_sfixed64_field": [-4, -5, -6],
        "repeated_sint32_field": [-7, -8, -9],
        "repeated_sint64_field": [-10, -11, -12],
        "repeated_uint32_field": [7, 8, 9],
        "repeated_uint64_field": [10, 11, 12],
        "repeated_double_field": [1.1, 2.2, 3.3],
        "repeated_float_field": [4.4, 5.5, 6.6],
        "repeated_bool_field": [true, false, true],
        "repeated_inner_message_field": [
            {"inner_field": "a", "inner_sint64_field": 1},
            {"inner_field": "b", "inner_sint64_field": 2},
        ],
    };

    """ + f'protobuf_data = protobuf_message(dict, schema_file="{str(schema_file_path)}");' + r"""

    $MSG = {
        "protobuf_data": protobuf_data,
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    protobuf_data = base64.b64decode(json.loads(file_final.read_log())["protobuf_data"])

    protobuf_message = load_protobuf_data(testcase_dir, schema_file_path, protobuf_data)

    assert protobuf_message.string_field == "foo"
    assert protobuf_message.bytes_field == b"\x01\x02\x03\x04\x05"
    assert protobuf_message.fixed32_field == 2147483647
    assert protobuf_message.fixed64_field == 9223372036854775807
    assert protobuf_message.sfixed32_field == -2147483648
    assert protobuf_message.sfixed64_field == -9223372036854775808
    assert protobuf_message.sint32_field == -2147483648
    assert protobuf_message.sint64_field == -9223372036854775808
    assert protobuf_message.uint32_field == 4294967295
    assert protobuf_message.uint64_field == 9223372036854775807
    assert math.isclose(protobuf_message.float_field, 123.456, rel_tol=1e-6)
    assert math.isclose(protobuf_message.double_field, 17976931348623157.123456, rel_tol=1e-6)
    assert protobuf_message.bool_field is True
    assert protobuf_message.map_string_string_field["key1"] == "value1"
    assert protobuf_message.map_string_string_field["key2"] == "value2"
    assert protobuf_message.inner_message_field.inner_field == "inner_value"
    assert protobuf_message.inner_message_field.inner_sint64_field == -9223372036854775808

    assert protobuf_message.repeated_string_field == ["item1", "item2", "item3"]
    assert list(protobuf_message.repeated_bytes_field) == [b"\x01\x02", b"\x03\x04"]
    assert list(protobuf_message.repeated_fixed32_field) == [1, 2, 3]
    assert list(protobuf_message.repeated_fixed64_field) == [4, 5, 6]
    assert list(protobuf_message.repeated_sfixed32_field) == [-1, -2, -3]
    assert list(protobuf_message.repeated_sfixed64_field) == [-4, -5, -6]
    assert list(protobuf_message.repeated_sint32_field) == [-7, -8, -9]
    assert list(protobuf_message.repeated_sint64_field) == [-10, -11, -12]
    assert list(protobuf_message.repeated_uint32_field) == [7, 8, 9]
    assert list(protobuf_message.repeated_uint64_field) == [10, 11, 12]
    assert all(math.isclose(a, b, rel_tol=1e-6) for a, b in zip(protobuf_message.repeated_double_field, [1.1, 2.2, 3.3]))
    assert all(math.isclose(a, b, rel_tol=1e-6) for a, b in zip(protobuf_message.repeated_float_field, [4.4, 5.5, 6.6]))
    assert list(protobuf_message.repeated_bool_field) == [True, False, True]
    assert len(protobuf_message.repeated_inner_message_field) == 2
    assert protobuf_message.repeated_inner_message_field[0].inner_field == "a"
    assert protobuf_message.repeated_inner_message_field[0].inner_sint64_field == 1
    assert protobuf_message.repeated_inner_message_field[1].inner_field == "b"
    assert protobuf_message.repeated_inner_message_field[1].inner_sint64_field == 2


def test_format_cef(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    parsed_cef = {
        "cef_version": "0",
        "device_vendor": "dummy|device|containing|header|separator|that|needs|to|be|backslash|escaped",
        "device_product": "dummy\\device\\product\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
        "device_version": "dummy device version containing extension pair separator that does not need to be escaped",
        "device_event_class_id": "1234",
        "event_name": "dummy=name=containing=extension=value=separator=that=does=not=need=to=be=escaped",
        "agent_severity": "5",
        "dummy_key1": "value",
        "dummy_key2": "value containing pair separators that does not need to be escaped",
        "dummy_key3": "value=containing=value=separators=that=needs=to=be=escaped",
        "dummy_key4": "value\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
    };
    $MSG = format_cef(parsed_cef);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == (
        "CEF:0|"
        "dummy\\|device\\|containing\\|header\\|separator\\|that\\|needs\\|to\\|be\\|backslash\\|escaped|"
        "dummy\\\\device\\\\product\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped|"
        "dummy device version containing extension pair separator that does not need to be escaped|"
        "1234|"
        "dummy=name=containing=extension=value=separator=that=does=not=need=to=be=escaped|"
        "5|"
        "dummy_key1=value "
        "dummy_key2=value containing pair separators that does not need to be escaped "
        "dummy_key3=value\\=containing\\=value\\=separators\\=that\\=needs\\=to\\=be\\=escaped "
        "dummy_key4=value\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped"
    )


def test_format_leef_version_1(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    parsed_leef = {
        "leef_version": "1.0",
        "vendor_name": "dummy|vendor|containing|header|separator|that|needs|to|be|backslash|escaped",
        "product_name": "dummy\\product\\name\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
        "product_version": "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped",
        "event_id": "1234",
        "dummy_key1": "value",
        "dummy_key3": "value=containing=value=separators=that=does=not=need=to=be=escaped",
        "dummy_key4": "value\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
    };
    $MSG = format_leef(parsed_leef);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == (
        "LEEF:1.0|"
        "dummy\\|vendor\\|containing\\|header\\|separator\\|that\\|needs\\|to\\|be\\|backslash\\|escaped|"
        "dummy\\\\product\\\\name\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped|"
        "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped|"
        "1234|"
        "dummy_key1=value\t"
        "dummy_key3=value=containing=value=separators=that=does=not=need=to=be=escaped\t"
        "dummy_key4=value\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped"
    )


def test_format_leef_version_2_no_delimiter(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    parsed_leef = {
        "leef_version": "2.0",
        "vendor_name": "dummy|vendor|containing|header|separator|that|needs|to|be|backslash|escaped",
        "product_name": "dummy\\product\\name\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
        "product_version": "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped",
        "event_id": "1234",
        "dummy_key1": "value",
        "dummy_key3": "value=containing=value=separators=that=does=not=need=to=be=escaped",
        "dummy_key4": "value\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
    };
    $MSG = format_leef(parsed_leef);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == (
        "LEEF:2.0|"
        "dummy\\|vendor\\|containing\\|header\\|separator\\|that\\|needs\\|to\\|be\\|backslash\\|escaped|"
        "dummy\\\\product\\\\name\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped|"
        "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped|"
        "1234|"
        "\t|"
        "dummy_key1=value\t"
        "dummy_key3=value=containing=value=separators=that=does=not=need=to=be=escaped\t"
        "dummy_key4=value\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped"
    )


def test_format_leef_version_2_empty_delimiter(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    parsed_leef = {
        "leef_version": "2.0",
        "vendor_name": "dummy|vendor|containing|header|separator|that|needs|to|be|backslash|escaped",
        "product_name": "dummy\\product\\name\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
        "product_version": "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped",
        "event_id": "1234",
        "leef_delimiter": "",
        "dummy_key1": "value",
        "dummy_key3": "value=containing=value=separators=that=does=not=need=to=be=escaped",
        "dummy_key4": "value\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
    };
    $MSG = format_leef(parsed_leef);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == (
        "LEEF:2.0|"
        "dummy\\|vendor\\|containing\\|header\\|separator\\|that\\|needs\\|to\\|be\\|backslash\\|escaped|"
        "dummy\\\\product\\\\name\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped|"
        "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped|"
        "1234|"
        "\t|"
        "dummy_key1=value\t"
        "dummy_key3=value=containing=value=separators=that=does=not=need=to=be=escaped\t"
        "dummy_key4=value\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped"
    )


def test_format_leef_version_2_space_delimiter(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    parsed_leef = {
        "leef_version": "2.0",
        "vendor_name": "dummy|vendor|containing|header|separator|that|needs|to|be|backslash|escaped",
        "product_name": "dummy\\product\\name\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
        "product_version": "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped",
        "event_id": "1234",
        "leef_delimiter": " ",
        "dummy_key1": "value",
        "dummy_key3": "value=containing=value=separators=that=does=not=need=to=be=escaped",
        "dummy_key4": "value\\containing\\backslash\\that\\needs\\to\\be\\backslash\\escaped",
    };
    $MSG = format_leef(parsed_leef);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == (
        "LEEF:2.0|"
        "dummy\\|vendor\\|containing\\|header\\|separator\\|that\\|needs\\|to\\|be\\|backslash\\|escaped|"
        "dummy\\\\product\\\\name\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped|"
        "dummy\tdevice\tversion\tcontaining\textension\tpair\tseparator\tthat\tdoes\tnot\tneed\tto\tbe\tescaped|"
        "1234|"
        " |"
        "dummy_key1=value "
        "dummy_key3=value=containing=value=separators=that=does=not=need=to=be=escaped "
        "dummy_key4=value\\\\containing\\\\backslash\\\\that\\\\needs\\\\to\\\\be\\\\backslash\\\\escaped"
    )


def test_str_replace(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    dal = "érik a szőlő, hajlik a vessző";
    $MSG = {
        "replace_all": str_replace(dal, "a", "egy"),
        "replace_some": str_replace(dal, "a", "egy", 1)
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"replace_all":"érik egy szőlő, hegyjlik egy vessző","replace_some":"érik egy szőlő, hajlik a vessző"}'


def test_str_strip(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    madar = " \n\r\t  szirti \t sas  \n\r\t";
    $MSG = {
        "strip": str_strip(madar),
        "lstrip": str_lstrip(madar),
        "rstrip": str_rstrip(madar),
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"strip":"szirti \\t sas","lstrip":"szirti \\t sas  \\n\\r\\t","rstrip":" \\n\\r\\t  szirti \\t sas"}'


def test_dict_to_pairs(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    dict = {
        "value_1": "foo",
        "value_2": "bar",
        "value_3": ["baz", "bax"],
    };
    $MSG = dict_to_pairs(dict, "key", "value");
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '[{"key":"value_1","value":"foo"},{"key":"value_2","value":"bar"},{"key":"value_3","value":["baz","bax"]}]'


def test_format_syslog_5424(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    formats = [];
    formats[] = format_syslog_5424("foobar", timestamp=datetime(1765146872.0));
    formats[] = format_syslog_5424("foobar", timestamp=datetime(1765146872.0), host="host-value", program="prog-value", pid="hihi", msgid="1234");
    formats[] = format_syslog_5424("foobar", timestamp=datetime(1765146872.0), sdata="[a b=\"c\"]");
    formats[] = format_syslog_5424("foobar", timestamp=datetime(1765146872.0), sdata="");
    formats[] = format_syslog_5424("foobar", timestamp=datetime(1765146872.0), sdata={"SecureAuth@27389": {"EventID": "90030"}});
    formats[] = format_syslog_5424("foobar", timestamp=datetime(1765146872.0), sdata=$SDATA);
    formats[] = format_syslog_5424("foobar", timestamp=datetime(1765146872.0), sdata=${values.sdata});
    $MSG = string(formats);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '[' \
        '"<13>1 2025-12-07T22:34:32.000000+00:00 - - - - - foobar\\n",' \
        '"<13>1 2025-12-07T22:34:32.000000+00:00 host-value prog-value hihi 1234 - foobar\\n",' \
        '"<13>1 2025-12-07T22:34:32.000000+00:00 - - - - [a b=\\"c\\"] foobar\\n",' \
        '"<13>1 2025-12-07T22:34:32.000000+00:00 - - - - - foobar\\n",' \
        '"<13>1 2025-12-07T22:34:32.000000+00:00 - - - - [SecureAuth@27389 EventID=\\"90030\\"] foobar\\n",' \
        '"<13>1 2025-12-07T22:34:32.000000+00:00 - - - - - foobar\\n",' \
        '"<13>1 2025-12-07T22:34:32.000000+00:00 - - - - [SecureAuth@27389 EventID=\\"90030\\"] foobar\\n"' \
        ']'


def test_format_sdata(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    formats = [];
    formats[] = format_sdata({"foo": {"bar": "baz"}});
    formats[] = format_sdata({"foo": {"bar": "baz", "x": "y"}, "SecureAuth@27389": {"EventID": "90030"}});
    formats[] = format_sdata({"foo": {"bar": "a\"b\\c]d"}});
    formats[] = format_sdata({"foo": {}});
    formats[] = format_sdata({});
    formats[] = format_sdata({"foo": {"bar": 42}});
    formats[] = format_sdata("not a dict") ?? "error";
    $MSG = string(formats);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '[' \
        '"[foo bar=\\"baz\\"]",' \
        '"[foo bar=\\"baz\\" x=\\"y\\"][SecureAuth@27389 EventID=\\"90030\\"]",' \
        '"[foo bar=\\"a\\\\\\"b\\\\\\\\c\\\\]d\\"]",' \
        '"[foo]",' \
        '"-",' \
        '"[foo bar=\\"42\\"]",' \
        '"error"' \
        ']'


def test_flatten(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            dict = {"top_level_field":42,"top_level_dict":{"inner_field":1337,"inner_dict":{"inner_inner_field":1}}};

            default_separator = dict;
            custom_separator = dict;

            flatten(default_separator);
            flatten(custom_separator, separator="->");

            $MSG = [default_separator, custom_separator];
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '[' \
        '{"top_level_field":42,"top_level_dict.inner_field":1337,"top_level_dict.inner_dict.inner_inner_field":1},' \
        '{"top_level_field":42,"top_level_dict->inner_field":1337,"top_level_dict->inner_dict->inner_inner_field":1}' \
        ']'


def test_flatten_when_moving_references(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
            # we are placing a mutable object inside our dict
            inner_list = [1,2,3,4];
            inner_dict = {"inner_inner_field":1};
            dict = {"top_level_field":42,"top_level_dict":{"inner_field":1337,"inner_dict":inner_dict,"inner_list":inner_list}};

            # now we are changing the list object to see if copy-on-write kicks in
            inner_list[]=5;
            inner_dict.inner_inner_field = 2;

            flatten(dict);

            $MSG = [dict,inner_list,inner_dict];
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '[' \
        '{"top_level_field":42,"top_level_dict.inner_field":1337,"top_level_dict.inner_dict.inner_inner_field":1,"top_level_dict.inner_list":[1,2,3,4]},' \
        '[1,2,3,4,5],' \
        '{"inner_inner_field":2}' \
        ']'


def test_uuid(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = string(uuid());
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    uuid_str = file_final.read_log().strip()
    assert re.match(r"^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$", uuid_str)


def test_uuid7(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = string(uuid7());
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    uuid_str = file_final.read_log().strip()
    assert re.match(r"^[0-9a-f]{8}-[0-9a-f]{4}-7[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$", uuid_str)


def test_random(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    r = random();
    n = random(10);
    $MSG = {
        "unit": r >= 0.0 and r < 1.0,
        "bound": n >= 0 and n < 10,
        "types": istype(r, "double") and istype(n, "integer"),
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"unit":true,"bound":true,"types":true}'


def test_digest(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = {
        "md5": md5("foobar"),
        "sha1": sha1("foobar"),
        "sha256": sha256("foobar"),
        "sha512": sha512("foobar"),
        "digest_default": digest("foobar"),
        "digest_custom": digest("kortefa", alg="md5"),
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == json.dumps(
        {
            "md5": hashlib.md5(b"foobar").hexdigest(),
            "sha1": hashlib.sha1(b"foobar").hexdigest(),
            "sha256": hashlib.sha256(b"foobar").hexdigest(),
            "sha512": hashlib.sha512(b"foobar").hexdigest(),
            "digest_default": base64.b64encode(hashlib.sha256(b"foobar").digest()).decode(),
            "digest_custom": base64.b64encode(hashlib.md5(b"kortefa").digest()).decode(),
        }, separators=(",", ":"),
    )


def test_base64(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = {
        "encode_string": base64_encode("foobar"),
        "encode_bytes": base64_encode(${values.bytes}),
        "decode": base64_decode("Zm9vYmFy"),
        "roundtrip": base64_decode(base64_encode("szilvafa")),
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == json.dumps(
        {
            "encode_string": base64.b64encode(b"foobar").decode(),
            "encode_bytes": base64.b64encode(b"binary whatever").decode(),
            "decode": base64.b64encode(b"foobar").decode(),
            "roundtrip": base64.b64encode(b"szilvafa").decode(),
        }, separators=(",", ":"),
    )


def test_urlencode(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = {
        "encode_plain": urlencode("foobar"),
        "encode_special": urlencode("kortefa/szilvafa?alma=1&dio=2"),
        "decode_plain": urldecode("foobar"),
        "decode_encoded": urldecode("kortefa%2Fszilvafa%3Falma%3D1%26dio%3D2"),
        "roundtrip": urldecode(urlencode("kortefa/szilvafa?alma=1&dio=2")),
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == json.dumps(
        {
            "encode_plain": "foobar",
            "encode_special": "kortefa%2Fszilvafa%3Falma%3D1%26dio%3D2",
            "decode_plain": "foobar",
            "decode_encoded": "kortefa/szilvafa?alma=1&dio=2",
            "roundtrip": "kortefa/szilvafa?alma=1&dio=2",
        }, separators=(",", ":"),
    )


def test_utf8(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = {
        "validate_valid": utf8_validate("körtefa"),
        "validate_invalid": utf8_validate("\x80\x81\x82"),
        "sanitize_valid": utf8_sanitize("körtefa"),
        "sanitize_invalid": utf8_sanitize("\x80\x81\x82"),
        "sanitize_invalid_idempotent": utf8_sanitize(utf8_sanitize("\x80\x81\x82")),
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == json.dumps(
        {
            "validate_valid": True,
            "validate_invalid": False,
            "sanitize_valid": "körtefa",
            "sanitize_invalid": "\\x80\\x81\\x82",
            "sanitize_invalid_idempotent": "\\x80\\x81\\x82",
        }, separators=(",", ":"), ensure_ascii=False,
    )


def test_hex(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = {
        "encode_string": hex_encode("foobar"),
        "encode_bytes": hex_encode(${values.bytes}),
        "decode": hex_decode("666f6f626172"),
        "roundtrip": hex_decode(hex_encode("szilvafa")),
    };
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == json.dumps(
        {
            "encode_string": b"foobar".hex(),
            "encode_bytes": b"binary whatever".hex(),
            "decode": base64.b64encode(b"foobar").decode(),
            "roundtrip": base64.b64encode(b"szilvafa").decode(),
        }, separators=(",", ":"),
    )


def test_glob_match_returns_true_on_match(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    result.wildcard_ext = glob_match("filename.log", ["*.log"]);
    result.wildcard_path = glob_match("/var/log/syslog", ["/var/log/*"]);
    result.question_mark = glob_match("file.txt", ["file.???"]);
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"wildcard_ext":true,"wildcard_path":true,"question_mark":true}'


def test_glob_match_works_with_a_string_pattern(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    result.match = glob_match("filename.log", "*.log");
    result.nomatch = glob_match("filename.log", "*.txt");
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"match":true,"nomatch":false}'


def test_glob_match_returns_false_when_no_pattern_matches(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    result.no_match = glob_match("filename.txt", ["*.log"]);
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"no_match":false}'


def test_glob_match_multiple_patterns(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    result = json();
    result.first_matches = glob_match("filename.log", ["*.log", "*.txt"]);
    result.second_matches = glob_match("filename.txt", ["*.log", "*.txt"]);
    result.none_matches = glob_match("filename.cfg", ["*.log", "*.txt"]);
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"first_matches":true,"second_matches":true,"none_matches":false}'


def test_subnet_ipv4_membership(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    net = subnet("192.168.0.0/24");
    result = json();
    result.member = "192.168.0.100" in net;
    result.non_member = "192.168.1.1" in net;
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"member":true,"non_member":false}'


def test_subnet_ipv6_membership(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    net = subnet("2001:db8::/32");
    result = json();
    result.member = "2001:db8::1" in net;
    result.non_member = "2001:db9::1" in net;
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"member":true,"non_member":false}'


def test_subnet_repr(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = repr(subnet("192.168.0.0/24"));
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == "subnet('192.168.0.0/255.255.255.0')"


def test_subnet_typecast_from_variable(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    cidr = "10.0.0.0/8";
    net = subnet(cidr);
    result = json();
    result.member = "10.1.2.3" in net;
    result.non_member = "11.0.0.1" in net;
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"member":true,"non_member":false}'


def test_subnet_host_bits_are_masked(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    # host bits in 192.168.0.5/24 should be masked: stored as 192.168.0.0/255.255.255.0
    $MSG = repr(subnet("192.168.0.5/24"));
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == "subnet('192.168.0.0/255.255.255.0')"


def test_ip_ipv4_repr(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = repr(ip("192.168.1.1"));
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == "ip('192.168.1.1')"


def test_ip_ipv6_repr(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = repr(ip("2001:db8::1"));
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == "ip('2001:db8::1')"


def test_ip_ipv4_in_subnet(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    net = subnet("192.168.0.0/24");
    result = json();
    result.member = ip("192.168.0.100") in net;
    result.non_member = ip("192.168.1.1") in net;
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"member":true,"non_member":false}'


def test_ip_ipv6_in_subnet(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    net = subnet("2001:db8::/32");
    result = json();
    result.member = ip("2001:db8::1") in net;
    result.non_member = ip("2001:db9::1") in net;
    $MSG = result;
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == '{"member":true,"non_member":false}'


def test_ip_typecast_from_variable(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    addr = "10.1.2.3";
    net = subnet("10.0.0.0/8");
    $MSG = string(ip(addr) in net);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == "true"


def test_ip_family_mismatch_fails(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    $MSG = "ok";
    net = subnet("192.168.0.0/24");
    if (ip("2001:db8::1") in net) {
        $MSG = "should not reach here";
    }
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    assert file_final.read_log() == "ok"
