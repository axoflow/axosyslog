#!/usr/bin/env python
#############################################################################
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
from axosyslog_light.syslog_ng_config.renderer import render_statement


# noqa: E122


def render_filterx_exprs(expressions):
    return '\n'.join(f"filterx {{ {expr} }};" for expr in expressions)


def render_log_exprs(expressions):
    return '\n'.join(expressions)


def create_config(config, init_exprs, init_log_exprs=(), true_exprs=(), false_exprs=(), final_log_exprs=(), final_exprs=(), msg="foobar", template="'$MSG\n'"):
    file_true = config.create_file_destination(file_name="dest-true.log", template=template)
    file_false = config.create_file_destination(file_name="dest-false.log", template=template)
    file_final = config.create_file_destination(file_name="dest-final.log", template=template)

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
            "values.json2" => json('{{"foo":{{"foo1":"foo1value","foo2":"foo2value"}},"bar":{{"bar1":"bar1value","bar2":"bar2value"}}}}'),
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

destination dest_final {{
    {render_statement(file_final)};
}};

log {{
    source(genmsg);
    {render_filterx_exprs(init_exprs)};
    {render_log_exprs(init_log_exprs)}
    if {{
        {render_filterx_exprs(true_exprs)}
        destination(dest_true);
    }} else {{
        {render_filterx_exprs(false_exprs)}
        destination(dest_false);
    }};
    {render_log_exprs(final_log_exprs)}
    {render_filterx_exprs(final_exprs)}
    destination(dest_final);
}};
"""
    config.set_raw_config(preamble)
    return (file_true, file_false, file_final)


def test_dict_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                };
                d2 = d;
                d2.bar = 'bar-changed';
                $MSG = string(d) + '--' + string(d2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """{"foo":"foovalue","bar":"barvalue"}--{"foo":"foovalue","bar":"bar-changed"}"""


def test_dict_unset_causes_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                };
                d2 = d;
                unset(d2.bar);
                $MSG = string(d) + '--' + string(d2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """{"foo":"foovalue","bar":"barvalue"}--{"foo":"foovalue"}"""


def test_dict_child_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                    },
                };
                d2 = d;
                d2.child.child_bar = 'bar-changed';
                $MSG = d.child.child_bar + '--' + d2.child.child_bar;
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == ("""barvalue--bar-changed""")


def test_dict_child_of_child_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                        'child2': {
                            'child2_foo':'foovalue',
                            'child2_bar':'barvalue',
                        },
                    },
                };
                d2 = d;
                d2.child.child2.child2_bar = 'bar-changed';
                $MSG = d.child.child2.child2_bar + '--' + d2.child.child2.child2_bar;
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == ("""barvalue--bar-changed""")


def test_dict_child_of_child_of_child_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                        'child2': {
                            'child2_foo':'foovalue',
                            'child2_bar':'barvalue',
                            'child3': {
                                'child3_foo':'foovalue',
                                'child3_bar':'barvalue',
                            },
                        },
                    },
                };
                d2 = d;
                d2.child.child2.child3.child3_bar = 'bar-changed';
                $MSG = d.child.child2.child3.child3_bar + '--' + d2.child.child2.child3.child3_bar;
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == ("""barvalue--bar-changed""")


def test_dict_literal_with_runtime_member_child_writes_land_in_the_dict(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                v = 'barvalue';
                d = {
                    'child': {
                        'child_bar': v,
                    },
                };
                d.child.child_bar = 'bar-changed';
                d.child['child_baz'] = 'baz-added';
                $MSG = string(d);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """{"child":{"child_bar":"bar-changed","child_baz":"baz-added"}}"""


def test_shared_child_dict_gets_unshared_at_the_first_setattr_on_original(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                        'child2': {
                            'child2_foo':'foovalue',
                            'child2_bar':'barvalue',
                            'child3': {
                                'child3_foo':'foovalue',
                                'child3_bar':'barvalue',
                                'child4': {
                                    'child4_foo':'foovalue',
                                    'child4_bar':'barvalue',
                                    'child5': {
                                        'child5_foo':'foovalue',
                                        'child5_bar':'barvalue',
                                    },
                                },
                            },
                        },
                    },
                };
                # make sure our "d" is not a clone of the cached literal
                d.child.child2.child3.child4.child5.added_key = 'added_key';

                # d2 is a clone of "d", sharing all of the dicts
                d2 = d;

                # change "d" and check if "d2" is unchanged
                d.child.child2.child3.child4.child5.added_key2 = 'added_key2';
                $MSG = [d, d2];
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == ("""[\
{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key","added_key2":"added_key2"}}}}}},\
{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key"}}}}}}\
]""")


def test_shared_child_dict_gets_unshared_at_the_first_setattr_on_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                        'child2': {
                            'child2_foo':'foovalue',
                            'child2_bar':'barvalue',
                            'child3': {
                                'child3_foo':'foovalue',
                                'child3_bar':'barvalue',
                                'child4': {
                                    'child4_foo':'foovalue',
                                    'child4_bar':'barvalue',
                                    'child5': {
                                        'child5_foo':'foovalue',
                                        'child5_bar':'barvalue',
                                    },
                                },
                            },
                        },
                    },
                };
                # make sure our "d" is not a clone of the cached literal
                d.child.child2.child3.child4.child5.added_key = 'added_key';

                # d2 is a clone of "d", sharing all of the dicts
                d2 = d;

                # change "d2" and check if "d" is unchanged
                d2.child.child2.child3.child4.child5.added_key2 = 'added_key2';
                $MSG = [d, d2];
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == ("""[\
{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key"}}}}}},\
{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key","added_key2":"added_key2"}}}}}}\
]""")


def test_shared_child_dict_of_clone_can_be_changed_after_the_original_has_changed(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                runtime_value = 'barvalue';
                d = {
                    'child': {
                        'child_bar': runtime_value,
                    },
                };
                d2 = d;
                d.foo = 'foovalue';
                d2.child.child_bar = 'bar-changed';
                $MSG = [d, d2];
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[{"child":{"child_bar":"barvalue"},"foo":"foovalue"},{"child":{"child_bar":"bar-changed"}}]"""


def test_recursive_setattring_of_the_same_dict_is_storing_the_old_version(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                        'child2': {
                            'child2_foo':'foovalue',
                            'child2_bar':'barvalue',
                            'child3': {
                                'child3_foo':'foovalue',
                                'child3_bar':'barvalue',
                                'child4': {
                                    'child4_foo':'foovalue',
                                    'child4_bar':'barvalue',
                                    'child5': {
                                        'child5_foo':'foovalue',
                                        'child5_bar':'barvalue',
                                    },
                                },
                            },
                        },
                    },
                };
                # make sure our "d" is not a clone of the cached literal
                d.child.child2.child3.child4.child5.added_key = 'added_key';

                # store "d" inside of "d" using setattr
                d.child.child2.child3.child4.child5.recursive = d;

                $MSG = d;
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == ("""\
{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key",\
"recursive":{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key"}}}}}}}}}}}}\
""")


def test_recursive_set_subscripting_of_the_same_dict_is_storing_the_old_version(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                        'child2': {
                            'child2_foo':'foovalue',
                            'child2_bar':'barvalue',
                            'child3': {
                                'child3_foo':'foovalue',
                                'child3_bar':'barvalue',
                                'child4': {
                                    'child4_foo':'foovalue',
                                    'child4_bar':'barvalue',
                                    'child5': {
                                        'child5_foo':'foovalue',
                                        'child5_bar':'barvalue',
                                    },
                                },
                            },
                        },
                    },
                };
                # make sure our "d" is not a clone of the cached literal
                d.child.child2.child3.child4.child5.added_key = 'added_key';

                # store "d" inside of "d" using set_subscript
                d.child.child2.child3.child4.child5["recursive"] = d;

                $MSG = d;
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == ("""\
{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key",\
"recursive":{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","child3":{"child3_foo":"foovalue","child3_bar":"barvalue","child4":{"child4_foo":"foovalue","child4_bar":"barvalue","child5":{"child5_foo":"foovalue","child5_bar":"barvalue","added_key":"added_key"}}}}}}}}}}}}\
""")


def test_recursive_plus_assign_of_the_same_dict_merges_the_old_version(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {
                    'foo':'foovalue',
                    'bar':'barvalue',
                    'child': {
                        'child_foo':'foovalue',
                        'child_bar':'barvalue',
                        'child2': {
                            'child2_foo':'foovalue',
                            'child2_bar':'barvalue',
                        },
                    },
                };
                # make sure our "d" is not a clone of the cached literal
                d.child.child2.added_key = 'added_key';

                # merge "d" inside of "d"
                d.child.child2 += d;

                $MSG = d;
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    # 2nd line is where we merged the top-level dict again
    assert file_true.read_log() == ("""\
{"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","added_key":"added_key",\
"foo":"foovalue","bar":"barvalue","child":{"child_foo":"foovalue","child_bar":"barvalue","child2":{"child2_foo":"foovalue","child2_bar":"barvalue","added_key":"added_key"}}}}}\
""")


def test_list_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                l = [1,2,3];
                l2 = l;
                l2[] = 4;
                $MSG = string(l) + '--' + string(l2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[1,2,3]--[1,2,3,4]"""


def test_list_child_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                l = [1,2,3,[4,5,6]];
                l2 = l;
                l2[3][] = 10;
                $MSG = string(l) + '--' + string(l2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[1,2,3,[4,5,6]]--[1,2,3,[4,5,6,10]]"""


def test_list_child_writes_after_a_change_of_the_list_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                runtime_value = 'orig';
                l = [{'child': runtime_value}, {'child': runtime_value}];
                l2 = l;
                l[] = 'added';
                l[-2].child = 'changed';
                $MSG = [l, l2];
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[[{"child":"orig"},{"child":"changed"},"added"],[{"child":"orig"},{"child":"orig"}]]"""


def test_list_child_of_child_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                l = [1,2,3,[4,5,6,{'foo':'foovalue','bar':'barvalue'}]];
                l2 = l;
                l2[3][3].baz = 'bazvalue';
                $MSG = string(l) + '--' + string(l2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == (
        """[1,2,3,[4,5,6,{"foo":"foovalue","bar":"barvalue"}]]--"""
        """[1,2,3,[4,5,6,{"foo":"foovalue","bar":"barvalue","baz":"bazvalue"}]]"""
    )


def test_list_unset_causes_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                l = [1,2,3,[4,5,6,{'foo':'foovalue','bar':'barvalue'}]];
                l2 = l;
                unset(l2[3][3]);
                $MSG = string(l) + '--' + string(l2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[1,2,3,[4,5,6,{"foo":"foovalue","bar":"barvalue"}]]--[1,2,3,[4,5,6]]"""


def test_list_mutable_elements_appended_from_another_list_cause_clone_when_changed_through_l1(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {'foo':'foovalue','bar':'barvalue'};
                l1 = [1,2,3];
                l2 = [4,5,6,d];
                l1 += l2;
                unset(l1[-1].foo);
                $MSG = string(l1) + '--' + string(l2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[1,2,3,4,5,6,{"bar":"barvalue"}]--[4,5,6,{"foo":"foovalue","bar":"barvalue"}]"""


def test_list_mutable_elements_appended_from_another_list_cause_clone_when_changed_through_l2(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {'foo':'foovalue','bar':'barvalue'};
                l1 = [1,2,3];
                l2 = [4,5,6,d];
                l1 += l2;
                unset(l2[-1].foo);
                $MSG = string(l1) + '--' + string(l2);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[1,2,3,4,5,6,{"foo":"foovalue","bar":"barvalue"}]--[4,5,6,{"bar":"barvalue"}]"""


def test_plus_on_child_of_shared_hierarchy(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {'child':['foo','bar']};
                result = d.child + ['foobar'];
                $MSG = string(result) + '--' + string(d);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """["foo","bar","foobar"]--{"child":["foo","bar"]}"""


def test_list_mutable_elements_from_tuple_cause_changes_to_be_dropped_when_mutated_through_tuple(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {'foo':'foovalue','bar':'barvalue'};
                t = tuple([1,2,3,d]);
                l = list(t);
                # this change is lost as we mutate a copy we extract from the tuple
                # we could probably raise an error when the top-level xref (parent == NULL) is floating
                unset(t[3].foo);
                $MSG = string(t) + '--' + string(l);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """(1,2,3,{"foo":"foovalue","bar":"barvalue"})--[1,2,3,{"foo":"foovalue","bar":"barvalue"}]"""


def test_list_mutable_elements_from_tuple_cause_clone_when_changed_through_list(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {'foo':'foovalue','bar':'barvalue'};
                t = tuple([1,2,3,d]);
                l = list(t);
                l[3];
                unset(l[3].foo);
                $MSG = string(t) + '--' + string(l);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """(1,2,3,{"foo":"foovalue","bar":"barvalue"})--[1,2,3,{"bar":"barvalue"}]"""


def test_tuple_changing_mutable_elements_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {'foo':'foovalue','bar':'barvalue'};
                t = tuple([1,2,3,[4,5,6,d]]);
                unset(d.foo);
                $MSG = string(t) + '--' + string(d);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """(1,2,3,[4,5,6,{"foo":"foovalue","bar":"barvalue"}])--{"bar":"barvalue"}"""


def test_parsed_cef_extensions_child_writes_land_in_the_dict(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                c = parse_cef('CEF:0|Vendor|Product|1.0|100|Name|5|src=1.1.1.1 dst=2.2.2.2', separate_extensions=true);
                c.extensions.src = '10.0.0.1';
                $MSG = string(c.extensions);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """{"src":"10.0.0.1","dst":"2.2.2.2"}"""


def test_parsed_xml_nested_element_writes_land_in_the_dict(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                x = parse_xml('<r><a><b>1</b></a></r>');
                x.r.a.b = 'changed';
                $MSG = string(x);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """{"r":{"a":{"b":"changed"}}}"""


def test_parsed_xml_repeated_element_writes_land_in_the_list(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                x = parse_xml('<r><a><b>1</b></a><a><b>2</b></a></r>');
                x.r.a[0].b = 'changed';
                $MSG = string(x);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """{"r":{"a":[{"b":"changed"},{"b":"2"}]}}"""


def test_dict_to_pairs_value_child_writes_land_in_the_pair(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                d = {'key_1': {'nested': 'orig'}};
                p = dict_to_pairs(d, 'key', 'value');
                p[0].value.nested = 'changed';
                $MSG = string(p);
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[{"key":"key_1","value":{"nested":"changed"}}]"""


def test_dict_to_pairs_value_child_writes_cause_clone(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                runtime_value = 'orig';
                d = {'key_1': {'nested': runtime_value}};
                p = dict_to_pairs(d, 'key', 'value');
                p[0].value.nested = 'changed in p';
                d.key_1.nested = 'changed in d';
                $MSG = [d, p];
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[{"key_1":{"nested":"changed in d"}},[{"key":"key_1","value":{"nested":"changed in p"}}]]"""


def test_list_writes_after_a_copy_is_flattened_land_in_the_original(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                runtime_value = 'orig';
                d = {'child': {'list': [runtime_value]}};
                d2 = d;
                flatten(d2);
                d.child.list[0] = 'changed';
                $MSG = [d, d2];
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[{"child":{"list":["changed"]}},{"child.list":["orig"]}]"""


def test_flattened_list_writes_land_in_the_dict(config, syslog_ng):
    (file_true, file_false, _) = create_config(
        config, [
            """
                runtime_value = 'orig';
                d = {'child': {'list': [runtime_value]}};
                d2 = d;
                flatten(d2);
                d2['child.list'][0] = 'changed';
                $MSG = [d, d2];
            """,
        ],
    )
    syslog_ng.start(config)

    assert file_true.get_stats()["processed"] == 1
    assert "processed" not in file_false.get_stats()
    assert file_true.read_log() == """[{"child":{"list":["orig"]}},{"child.list":["changed"]}]"""


def test_set_timestamp_and_set_pri_do_not_leak_into_sibling_paths(config, syslog_ng):
    template = "'$ISODATE $PRI\n'"
    file_a = config.create_file_destination(file_name="dest-a.log", template=template)
    file_b = config.create_file_destination(file_name="dest-b.log", template=template)

    config.set_raw_config(f"""
@version: {config.get_version()}

options {{ stats(level(1)); }};

source genmsg {{
    example-msg-generator(num(1) template("foobar"));
}};

destination dest_a {{
    {render_statement(file_a)};
}};

destination dest_b {{
    {render_statement(file_b)};
}};

log {{
    source(genmsg);
    filterx {{
        set_timestamp(strptime("2010-01-01T00:00:00 +0000", "%Y-%m-%dT%H:%M:%S %z"));
        set_pri(100);
    }};
    log {{
        filterx {{
            set_timestamp(strptime("2000-01-01T00:00:00 +0000", "%Y-%m-%dT%H:%M:%S %z"));
            set_pri(10);
        }};
        destination(dest_a);
    }};
    log {{
        destination(dest_b);
    }};
}};
""")
    syslog_ng.start(config)

    assert file_a.get_stats()["processed"] == 1
    assert file_b.get_stats()["processed"] == 1
    assert file_a.read_log() == "2000-01-01T00:00:00+00:00 10"
    assert file_b.read_log() == "2010-01-01T00:00:00+00:00 100"
