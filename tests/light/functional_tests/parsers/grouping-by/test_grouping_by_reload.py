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
from axosyslog_light.syslog_ng_config.renderer import render_statement


def create_config(config, sources, log_paths):
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")

    source_statements = "\n".join(
        f"source {name} {{ {render_statement(source)}; }};" for name, source in sources.items()
    )
    log_statements = "\n".join(
        f"log {{ source({name}); parser(p_gby); destination(d_file); }};" for name in log_paths
    )
    config.set_raw_config(f"""
@version: {config.get_version()}

{source_statements}

destination d_file {{ {render_statement(file_destination)}; }};

parser p_gby {{
    grouping-by(
        key("k")
        trigger("$(context-length)" == "2")
        aggregate(value("MESSAGE" "$(list-head $(context-values ${{MSG}}))>${{MSG}}"))
        timeout(3600)
    );
}};

{log_statements}
""")
    return file_destination


def read_lines(file_destination, count):
    return [line.strip() for line in file_destination.read_logs(count)]


def test_grouping_by_instances_keep_their_state_across_a_reload(config, port_allocator, syslog_ng):
    sources = {
        name: config.create_network_source(port=port_allocator(), flags="no-parse")
        for name in ("s0", "s1", "s2")
    }

    # the same grouping-by() referenced from two log paths: two instances
    file_destination = create_config(config, sources, ["s1", "s2"])
    syslog_ng.start(config)

    sources["s1"].write_log("a1")
    assert read_lines(file_destination, 1) == ["a1"]
    sources["s2"].write_log("b1")
    assert read_lines(file_destination, 1) == ["b1"]

    # a new reference before them: counting the references, the instance
    # after s1 would continue the state of the one after s2
    file_destination = create_config(config, sources, ["s0", "s1", "s2"])
    syslog_ng.reload(config)

    sources["s1"].write_log("a2")
    sources["s2"].write_log("b2")

    # the first two are the messages before the reload, then each instance
    # closes its own context, started before the reload (the first message
    # of the context and the one closing it): the originals pass through too
    lines = read_lines(file_destination, 6)
    assert sorted(lines[2:]) == ["a1>a2", "a2", "b1>b2", "b2"]
