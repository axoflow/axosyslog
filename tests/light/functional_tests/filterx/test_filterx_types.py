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
import json

from axosyslog_light.syslog_ng_config.renderer import render_statement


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


def test_type_dict(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable={"foo":"foovalue", "bar": "barvalue", "int":5, "null":null, "double": 3.14, "datetime":datetime('2006-02-11T10:34:56.123+01:00')};
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """{"foo":"foovalue","bar":"barvalue","int":5,"null":null,"double":3.1400000000000001,"datetime":datetime(1139650496.123000)}"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == """{"foo":"foovalue","bar":"barvalue","int":5,"null":null,"double":3.1400000000000001,"datetime":"1139650496.123000"}"""


def test_type_list(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable={"foo":"foovalue", "bar": "barvalue", "int":5, "null":null, "double": 3.14, "datetime":datetime('2006-02-11T10:34:56.123+01:00')};
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """{"foo":"foovalue","bar":"barvalue","int":5,"null":null,"double":3.1400000000000001,"datetime":datetime(1139650496.123000)}"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == """{"foo":"foovalue","bar":"barvalue","int":5,"null":null,"double":3.1400000000000001,"datetime":"1139650496.123000"}"""


def test_type_tuple(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable = {};
    variable.just_an_expr = ("alma");
    variable.singleton = ("alma",);
    variable.pair = ("alma","korte");
    variable.triplet = ("alma","korte","barack");
    variable.four = ("alma","korte","barack","dio");
    variable.five = ("alma","korte","barack","dio","szilva");
    variable.six = ("alma","korte","barack","dio","szilva","mango");
    variable.trailing_comma = ("alma","korte","barack",);

    $MSG = {};
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """{"just_an_expr":"alma","singleton":("alma",),"pair":("alma","korte"),"triplet":("alma","korte","barack"),"four":("alma","korte","barack","dio"),"five":("alma","korte","barack","dio","szilva"),"six":("alma","korte","barack","dio","szilva","mango"),"trailing_comma":("alma","korte","barack")}"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == """{"just_an_expr":"alma","singleton":["alma"],"pair":["alma","korte"],"triplet":["alma","korte","barack"],"four":["alma","korte","barack","dio"],"five":["alma","korte","barack","dio","szilva"],"six":["alma","korte","barack","dio","szilva","mango"],"trailing_comma":["alma","korte","barack"]}"""


def test_type_bytes(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=bytes("test message");
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """bytes("test message")"""
    assert msg["string"] == """test message"""
    assert msg["json"] == '"dGVzdCBtZXNzYWdl"'


def test_type_protobuf(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=protobuf(bytes("test message"));
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """protobuf("test message")"""
    assert msg["string"] == """test message"""
    assert msg["json"] == '"dGVzdCBtZXNzYWdl"'


def test_type_int(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=155;
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == '155'
    assert msg["string"] == msg["repr"]
    assert msg["json"] == '155'


def test_type_double(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=3.14;
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == '3.1400000000000001'
    assert msg["string"] == msg["repr"]
    assert msg["json"] == '3.1400000000000001'


def test_type_bool(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=true;
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == 'true'
    assert msg["string"] == msg["repr"]
    assert msg["json"] == 'true'


def test_type_datetime(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=datetime('2006-02-11T10:34:56.000+01:00');
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == 'datetime(1139650496.000000)'
    assert msg["string"] == '1139650496.000000'
    # FIXME: this could possibly be a number instead of a string
    assert msg["json"] == '"1139650496.000000"'


def test_type_metrics_labels(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=metrics_labels({"foo": "foovalue", "bar": "barvalue"});
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """metrics_labels('{foo="foovalue",bar="barvalue"}')"""
    # reading the labels sorts and dedups them
    assert msg["string"] == """metrics_labels('{bar="barvalue",foo="foovalue"}')"""
    assert msg["json"] == '{"bar":"barvalue","foo":"foovalue"}'


def test_type_otel_array(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=otel_array([1, 2]);
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """otel_array({"values":[{"intValue":"1"},{"intValue":"2"}]})"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == '[1,2]'


def test_type_otel_kvlist(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=otel_kvlist({'foo': 42});
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """otel_kvlist({"values":[{"key":"foo","value":{"intValue":"42"}}]})"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == '{"foo":42}'


def test_type_otel_logrecord(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=otel_logrecord({"body":"payload", "attributes":{"foo":"bar"}});
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """otel_logrecord({"body":{"stringValue":"payload"},"attributes":[{"key":"foo","value":{"stringValue":"bar"}}]})"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == '{"body":"payload","attributes":{"foo":"bar"}}'


def test_type_otel_resource(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=otel_resource({"attributes":{"resource":"res-attribute"}, "dropped_attributes_count": 444});
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """otel_resource({"attributes":[{"key":"resource","value":{"stringValue":"res-attribute"}}],"droppedAttributesCount":444})"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == '{"attributes":{"resource":"res-attribute"},"dropped_attributes_count":444}'


def test_type_otel_scope(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=otel_scope({"name":$MESSAGE, "version":"one", "attributes":{"foo":"bar"}, "dropped_attributes_count": 333});
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """otel_scope({"name":"foobar","version":"one","attributes":[{"key":"foo","value":{"stringValue":"bar"}}],"droppedAttributesCount":333})"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == '{"name":"foobar","version":"one","attributes":{"foo":"bar"},"dropped_attributes_count":333}'


def test_type_pubsub_message(config, syslog_ng):
    (file_final,) = create_config(
        config, r"""
    variable=pubsub_message('msg', {'k': 'v'});
    $MSG = json();
    $MSG.repr = repr(variable);
    $MSG.string = string(variable);
    $MSG.json = format_json(variable);
    """,
    )
    syslog_ng.start(config)

    assert file_final.get_stats()["processed"] == 1
    msg = json.loads(file_final.read_log())
    assert msg["repr"] == """pubsub_message({"data":"bXNn","attributes":{"k":"v"}})"""
    assert msg["string"] == msg["repr"]
    assert msg["json"] == """{"data":"bXNn","attributes":{"k":"v"}}"""
