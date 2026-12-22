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
import json
import time

import pytest
from axosyslog_light.syslog_ng_config.renderer import render_statement


def create_config(config, port_allocator, aggregate_call, port=None):
    network_source = config.create_network_source(port=port or port_allocator(), flags="no-parse")
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")

    raw_config = f"""
@version: {config.get_version()}

options {{ stats(level(1)); }};

source s_net {{
    {render_statement(network_source)};
}};

destination d_file {{
    {render_statement(file_destination)};
}};

log {{
    source(s_net);
    filterx {{
        input = parse_json($MSG);
        (status, values) = {aggregate_call};
        $MSG = json();
        $MSG.status = status;
        $MSG.values = values;
    }};
    destination(d_file);
}};
"""
    config.set_raw_config(raw_config)
    return network_source, file_destination


def create_junction_config(config, port_allocator, aggregate_call):
    network_source = config.create_network_source(port=port_allocator(), flags="no-parse")
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")
    file_destination2 = config.create_file_destination(file_name="output2.log", template="'$MSG\n'")

    raw_config = f"""
@version: {config.get_version()}

options {{ stats(level(1)); }};

source s_net {{
    {render_statement(network_source)};
}};

destination d_file {{
    {render_statement(file_destination)};
}};

destination d_file2 {{
    {render_statement(file_destination2)};
}};

log {{
    source(s_net);
    filterx {{
        input = parse_json($MSG);
        (status, values) = {aggregate_call};
        declare result = {{"status": status, "values": values}};
    }};
    junction {{
        channel {{
            filterx {{
                $MSG = format_json(result);
            }};
            destination(d_file);
        }};
        channel {{
            destination(d_file2);
        }};
    }};
}};
"""
    config.set_raw_config(raw_config)
    return network_source, file_destination


def create_atomic_config(
    config, port_allocator, committing_status, network_source=None, preamble="", aggregate_args="timeout=1",
):
    """aggregate() in an "if atomic" block, which commits only if aggregate()
    returned @committing_status, the live evaluation or the timeout"""
    if network_source is None:
        network_source = config.create_network_source(port=port_allocator(), flags="no-parse")
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")

    raw_config = f"""
@version: {config.get_version()}

options {{ stats(level(1)); }};

source s_net {{
    {render_statement(network_source)};
}};

destination d_file {{
    {render_statement(file_destination)};
}};

log {{
    source(s_net);
    filterx {{
        {preamble}
        input = parse_json($MSG);
        before = "b";
        $before_mt = "B";
        if atomic {{
            inside = "committed";
            $inside_mt = "I";
            (status, values) = aggregate(key=(input["key"]), values={{"cnt": input["cnt"]}}, {aggregate_args});
            status == "{committing_status}";
            total = values["cnt"];
        }} else {{
            inside = "rolled back";
            total = -1;
        }};
        $MSG = json();
        $MSG.before = before;
        $MSG.before_mt = isset($before_mt);
        $MSG.inside = inside;
        $MSG.inside_mt = isset($inside_mt);
        $MSG.total = total;
    }};
    destination(d_file);
}};
"""
    config.set_raw_config(raw_config)
    return network_source, file_destination


def send_messages(network_source, messages):
    network_source.write_logs([json.dumps(message) for message in messages])


def read_results(file_destination, count):
    return [json.loads(line) for line in file_destination.read_logs(count)]


def test_basic_aggregation_sums_values_for_repeated_key(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1},
            {"key": "host-a", "cnt": 2},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 1}}
    assert results[1] == {"status": "absorbed", "values": {"cnt": 3}}


def test_basic_aggregation_keeps_separate_state_per_key(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1},
            {"key": "host-b", "cnt": 10},
            {"key": "host-a", "cnt": 1},
        ],
    )

    results = read_results(file_destination, 3)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 1}}
    assert results[1] == {"status": "absorbed", "values": {"cnt": 10}}
    assert results[2] == {"status": "absorbed", "values": {"cnt": 2}}


def test_basic_aggregation_merges_multiple_fields_independently(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"a": input["a"], "b": input["b"]}, timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "a": 1, "b": 100},
            {"key": "host-a", "a": 2, "b": 200},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[0] == {"status": "absorbed", "values": {"a": 1, "b": 100}}
    assert results[1] == {"status": "absorbed", "values": {"a": 3, "b": 300}}


def test_close_argument_finalizes_entry_and_starts_fresh_afterwards(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, close=input["close"], timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1, "close": False},
            {"key": "host-a", "cnt": 2, "close": True},
            {"key": "host-a", "cnt": 5, "close": False},
        ],
    )

    results = read_results(file_destination, 3)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 1}}
    assert results[1] == {"status": "closed", "values": {"cnt": 3}}
    assert results[2] == {"status": "absorbed", "values": {"cnt": 5}}


def test_close_argument_only_affects_the_closed_key(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, close=input["close"], timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1, "close": False},
            {"key": "host-b", "cnt": 10, "close": False},
            {"key": "host-a", "cnt": 1, "close": True},
            {"key": "host-b", "cnt": 10, "close": False},
        ],
    )

    results = read_results(file_destination, 4)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 1}}
    assert results[1] == {"status": "absorbed", "values": {"cnt": 10}}
    assert results[2] == {"status": "closed", "values": {"cnt": 2}}
    assert results[3] == {"status": "absorbed", "values": {"cnt": 20}}


@pytest.mark.timing
def test_timeout_expires_entry_and_emits_accumulated_values(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, timeout=1)',
    )
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])

    results = read_results(file_destination, 1)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 7}}

    results = read_results(file_destination, 1)
    assert results[0] == {"status": "timeout", "values": {"cnt": 7}}


@pytest.mark.timing
def test_close_argument_cancels_the_pending_timeout(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, close=input["close"], timeout=1)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1, "close": False},
            {"key": "host-a", "cnt": 2, "close": True},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[1]["status"] == "closed"

    # the timer that was armed for the first message must have been
    # cancelled by the close, otherwise a spurious third ("timeout") message
    # would show up here
    time.sleep(1.5)
    assert file_destination.get_stats()["processed"] == 2


@pytest.mark.timing
def test_timeout_is_armed_only_once_per_entry(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, timeout=1)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1},
            {"key": "host-a", "cnt": 2},
        ],
    )
    read_results(file_destination, 2)

    # only the first message of the key should have armed a timer, so
    # exactly one ("timeout") replay is expected, not two
    results = read_results(file_destination, 1)
    assert results[0] == {"status": "timeout", "values": {"cnt": 3}}

    time.sleep(1.5)
    assert file_destination.get_stats()["processed"] == 3


def test_merge_failure_discards_the_whole_context(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"a": input["a"], "b": input["b"]}, timeout=3600)',
    )
    syslog_ng.start(config)

    # message #2: "a" merges fine (1 + 2), then sum(1, null) for "b" fails,
    # so the group is half-updated at that point and the message is dropped
    send_messages(
        network_source, [
            {"key": "host-a", "a": 1, "b": 1},
            {"key": "host-a", "a": 2, "b": None},
            {"key": "host-a", "a": 1, "b": 1},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[0] == {"status": "absorbed", "values": {"a": 1, "b": 1}}
    # the failed merge discarded the group: message #3 starts over rather
    # than reading a=4 (1 + the half-merged 2 + 1), b=2
    assert results[1] == {"status": "absorbed", "values": {"a": 1, "b": 1}}


def test_merge_failure_still_honors_a_close_on_the_next_message(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, close=input["close"], timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1, "close": False},
            {"key": "host-a", "cnt": None, "close": True},
            {"key": "host-a", "cnt": 5, "close": True},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 1}}
    # message #2 failed to merge (and was dropped, close= and all), which
    # discarded the group; message #3 opens and closes a fresh one
    assert results[1] == {"status": "closed", "values": {"cnt": 5}}


@pytest.mark.timing
def test_merge_failure_cancels_the_pending_timeout(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, timeout=1)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "cnt": 1},
            {"key": "host-a", "cnt": None},
        ],
    )

    results = read_results(file_destination, 1)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 1}}

    # the failed merge discarded the group along with its timer: no
    # ("timeout") replay of the discarded state may show up
    time.sleep(1.5)
    assert file_destination.get_stats()["processed"] == 1


def test_aggregators_argument_selects_replace_for_named_field_and_sum_for_others(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"total": input["amount"], "last": input["amount"]}, '
        'aggregators={"last": "replace"}, timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "amount": 100},
            {"key": "host-a", "amount": 200},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[0] == {"status": "absorbed", "values": {"total": 100, "last": 100}}
    assert results[1] == {"status": "absorbed", "values": {"total": 300, "last": 200}}


def test_aggregators_argument_defaults_unlisted_fields_to_sum(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"total": input["amount"], "last": input["amount"]}, '
        'aggregators={}, timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "amount": 3},
            {"key": "host-a", "amount": 4},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[1] == {"status": "absorbed", "values": {"total": 7, "last": 7}}


def test_aggregators_argument_rejects_unknown_function_name(config, port_allocator, syslog_ng):
    create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"total": input["amount"]}, '
        'aggregators={"total": "no-such-function"}, timeout=3600)',
    )

    with pytest.raises(Exception):
        syslog_ng.start(config)


def test_aggregators_argument_supports_count_min_max_average(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), '
        'values={"n": input["amount"], "lo": input["amount"], "hi": input["amount"], "avg": input["amount"]}, '
        'aggregators={"n": "count", "lo": "min", "hi": "max", "avg": "average"}, timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "amount": 10},
            {"key": "host-a", "amount": 4},
            {"key": "host-a", "amount": 7},
        ],
    )

    results = read_results(file_destination, 3)
    assert results[0] == {"status": "absorbed", "values": {"n": 1, "lo": 10, "hi": 10, "avg": 10.0}}
    assert results[1] == {"status": "absorbed", "values": {"n": 2, "lo": 4, "hi": 10, "avg": 7.0}}
    assert results[2] == {"status": "absorbed", "values": {"n": 3, "lo": 4, "hi": 10, "avg": 7.0}}


def test_count_aggregator_does_not_count_null_values(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"n": input["amount"]}, aggregators={"n": "count"}, timeout=3600)',
    )
    syslog_ng.start(config)

    send_messages(
        network_source, [
            {"key": "host-a", "amount": 1},
            {"key": "host-a", "amount": None},
            {"key": "host-a", "amount": 2},
            {"key": "host-a", "amount": None},
        ],
    )

    results = read_results(file_destination, 4)
    assert results[0] == {"status": "absorbed", "values": {"n": 1}}
    assert results[1] == {"status": "absorbed", "values": {"n": 1}}
    assert results[2] == {"status": "absorbed", "values": {"n": 2}}
    assert results[3] == {"status": "absorbed", "values": {"n": 2}}


def test_aggregators_as_number_variants_coerce_string_values(config, port_allocator, syslog_ng):
    network_source, file_destination = create_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), '
        'values={"total": input["amount"], "lo": input["amount"], "hi": input["amount"], "avg": input["amount"]}, '
        'aggregators={"total": "sum_as_number", "lo": "min_as_number", "hi": "max_as_number", '
        '"avg": "average_as_number"}, timeout=3600)',
    )
    syslog_ng.start(config)

    # "amount" arrives as a string, not a number: the plain sum/min/max/average
    # aggregators would fail to merge it past the first message
    send_messages(
        network_source, [
            {"key": "host-a", "amount": "5"},
            {"key": "host-a", "amount": "3"},
        ],
    )

    results = read_results(file_destination, 2)
    assert results[0] == {"status": "absorbed", "values": {"total": 5, "lo": 5, "hi": 5, "avg": 5.0}}
    assert results[1] == {"status": "absorbed", "values": {"total": 8, "lo": 3, "hi": 5, "avg": 4.0}}


def test_id_argument_survives_a_config_reload(config, port_allocator, syslog_ng):
    port = port_allocator()
    aggregate_call = 'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, id="reload-test", timeout=3600)'

    network_source, file_destination_before = create_config(config, port_allocator, aggregate_call, port=port)
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 1}])
    # wait for the pre-reload message to be fully processed before reloading,
    # otherwise it could race with the reload and land in either generation
    results_before = read_results(file_destination_before, 1)
    assert results_before[0] == {"status": "absorbed", "values": {"cnt": 1}}

    # rebuild the exact same config (as a real reload normally would, e.g.
    # after editing something unrelated elsewhere in the file) and reload;
    # network_source is just a client-side socket helper bound to `port`,
    # still valid for sending after the reload since the port doesn't change
    _, file_destination_after = create_config(config, port_allocator, aggregate_call, port=port)
    syslog_ng.reload(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 1}])

    # 1 (before reload) + 1 (after reload) == 2: the running total survived
    # the reload instead of starting over
    results_after = read_results(file_destination_after, 2)
    assert results_after[1] == {"status": "absorbed", "values": {"cnt": 2}}


def test_without_id_argument_state_does_not_survive_a_config_reload(config, port_allocator, syslog_ng):
    port = port_allocator()
    aggregate_call = 'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, timeout=3600)'

    network_source, file_destination_before = create_config(config, port_allocator, aggregate_call, port=port)
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 1}])
    results_before = read_results(file_destination_before, 1)
    assert results_before[0] == {"status": "absorbed", "values": {"cnt": 1}}

    _, file_destination_after = create_config(config, port_allocator, aggregate_call, port=port)
    syslog_ng.reload(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 1}])

    # starts fresh at 1, NOT 2 -- no id means no carry-over across a reload
    results_after = read_results(file_destination_after, 2)
    assert results_after[1] == {"status": "absorbed", "values": {"cnt": 1}}


def create_replay_across_reload_config(config, network_source, preamble, before_block=""):
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")

    config.set_raw_config(f"""
@version: {config.get_version()}

source s_net {{
    {render_statement(network_source)};
}};

destination d_file {{
    {render_statement(file_destination)};
}};

log {{
    source(s_net);
    {before_block}
    filterx {{
        {preamble}
        input = parse_json($MSG);
        tag = input["key"];
        (status, values) = aggregate(key=(input["key"]), values={{"cnt": input["cnt"]}}, id="replay-test", timeout=3);
        $MSG = json();
        $MSG.status = status;
        $MSG.values = values;
        $MSG.tag = tag;
    }};
    destination(d_file);
}};
""")
    return file_destination


@pytest.mark.timing
def test_timeout_replay_after_a_config_reload_runs_in_the_new_config(config, port_allocator, syslog_ng):
    network_source = config.create_network_source(port=port_allocator(), flags="no-parse")

    # the first variable of the block, by registration order: dropping it
    # from the new configuration moves every other variable to another slot
    file_destination_before = create_replay_across_reload_config(config, network_source, 'first = "x";')
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])
    results_before = read_results(file_destination_before, 1)
    assert results_before[0] == {"status": "absorbed", "values": {"cnt": 7}, "tag": "host-a"}

    file_destination_after = create_replay_across_reload_config(config, network_source, "")
    syslog_ng.reload(config)

    # the group was snapshotted in the old configuration, but is replayed
    # through the new one, still seeing what the block set before aggregate()
    results_after = read_results(file_destination_after, 2)
    assert results_after[1] == {"status": "timeout", "values": {"cnt": 7}, "tag": "host-a"}


@pytest.mark.timing
def test_timeout_replay_after_a_config_reload_is_dropped_if_its_block_moved(config, port_allocator, syslog_ng):
    network_source = config.create_network_source(port=port_allocator(), flags="no-parse")

    file_destination_before = create_replay_across_reload_config(config, network_source, "")
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])
    assert read_results(file_destination_before, 1)[0] == {"status": "absorbed", "values": {"cnt": 7}, "tag": "host-a"}

    # another filterx block takes the place of the aggregate's one
    file_destination_after = create_replay_across_reload_config(
        config, network_source, "", before_block='filterx { true; };',
    )
    syslog_ng.reload(config)

    time.sleep(5)
    assert syslog_ng.is_message_in_console_log("FilterX block to resume is not in the configuration anymore")
    assert len(file_destination_after.read_all()) == 1


@pytest.mark.timing
def test_timeout_replay_survives_a_junction_after_the_aggregate_block(config, port_allocator, syslog_ng):
    network_source, file_destination = create_junction_config(
        config, port_allocator,
        'aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, timeout=1)',
    )
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])

    results = read_results(file_destination, 1)
    assert results[0] == {"status": "absorbed", "values": {"cnt": 7}}

    results = read_results(file_destination, 1)
    assert results[0] == {"status": "timeout", "values": {"cnt": 7}}


def test_nested_values_keyed_by_message_content_survive_the_next_message(config, port_allocator, syslog_ng):
    network_source = config.create_network_source(port=port_allocator(), flags="no-parse")
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")

    config.set_raw_config(f"""
@version: {config.get_version()}

source s_net {{
    {render_statement(network_source)};
}};

log {{
    source(s_net);
    filterx {{
        t = regexp_search($MSG, /type=(?<t>[A-Z]+)/).t;
        (status, values) = aggregate(key=("k"), values={{"records": {{t: $MSG}}}}, timeout=3600);
        $MSG = format_json(values);
    }};
    destination {{ {render_statement(file_destination)}; }};
}};
""")
    syslog_ng.start(config)

    messages = ["type=SYSCALL msg=1", "type=PATH msg=2", "type=EOE msg=3"]
    network_source.write_logs(messages)

    assert read_results(file_destination, 3)[2] == {
        "records": {"SYSCALL": messages[0], "PATH": messages[1], "EOE": messages[2]},
    }


COMMITTED = {"before": "b", "before_mt": True, "inside": "committed", "inside_mt": True, "total": 7}
ROLLED_BACK = {"before": "b", "before_mt": True, "inside": "rolled back", "inside_mt": False, "total": -1}


@pytest.mark.timing
def test_timeout_resumes_in_an_atomic_block_and_commits_it(config, port_allocator, syslog_ng):
    network_source, file_destination = create_atomic_config(config, port_allocator, "timeout")
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])

    # the live evaluation rolls the block back, the resumed one commits it
    assert read_results(file_destination, 1)[0] == ROLLED_BACK
    assert read_results(file_destination, 1)[0] == COMMITTED


@pytest.mark.timing
def test_timeout_resumes_in_an_atomic_block_and_rolls_it_back(config, port_allocator, syslog_ng):
    network_source, file_destination = create_atomic_config(config, port_allocator, "absorbed")
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])

    # the snapshot was taken in the block before the live evaluation
    # committed it: the resumed one rolls it back
    assert read_results(file_destination, 1)[0] == COMMITTED
    assert read_results(file_destination, 1)[0] == ROLLED_BACK


@pytest.mark.timing
@pytest.mark.parametrize(
    "committing_status, live, resumed",
    [("timeout", ROLLED_BACK, COMMITTED), ("absorbed", COMMITTED, ROLLED_BACK)],
    ids=["commits", "rolls-back"],
)
def test_timeout_resumes_in_an_atomic_block_after_a_config_reload(
    config, port_allocator, syslog_ng, committing_status, live, resumed,
):
    aggregate_args = 'id="atomic-reload-test", timeout=3'
    # dropping the first variable of the block from the new configuration
    # moves the variables of the open frame to other slots too
    network_source, file_destination = create_atomic_config(
        config, port_allocator, committing_status, preamble='first = "x";', aggregate_args=aggregate_args,
    )
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])
    assert read_results(file_destination, 1)[0] == live

    _, file_destination = create_atomic_config(
        config, port_allocator, committing_status, network_source=network_source, aggregate_args=aggregate_args,
    )
    syslog_ng.reload(config)

    assert read_results(file_destination, 2)[1] == resumed


@pytest.mark.timing
@pytest.mark.parametrize(
    "fail_in_replay",
    [False, True],
    ids=["commits", "fails"],
)
def test_timeout_in_a_called_named_body_replays_through_the_call(
    config, port_allocator, syslog_ng, fail_in_replay,
):
    network_source = config.create_network_source(port=port_allocator(), flags="no-parse")
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")

    # a falsy statement fails the body in the replay if fail_in_replay is
    # set: the call fails, and with it the caller, as in a live evaluation
    config.set_raw_config(f"""
@version: {config.get_version()}

source s_net {{
    {render_statement(network_source)};
}};

filterx "aggregate_in_body" {{
    input = parse_json($MSG);
    (status, values) = aggregate(key=(input["key"]), values={{"cnt": input["cnt"]}}, timeout=1);
    $MSG = json();
    $MSG.status = status;
    $MSG.values = values;
    status == "absorbed" or not {str(fail_in_replay).lower()};
}};

log {{
    source(s_net);
    filterx {{
        aggregate_in_body();
        $MSG.caller = "continued";
    }};
    destination {{ {render_statement(file_destination)}; }};
}};
""")
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "host-a", "cnt": 7}])

    assert read_results(file_destination, 1)[0] == {"status": "absorbed", "values": {"cnt": 7}, "caller": "continued"}
    if not fail_in_replay:
        assert read_results(file_destination, 1)[0] == {"status": "timeout", "values": {"cnt": 7}, "caller": "continued"}
    else:
        # the replay is dropped
        time.sleep(2)
        assert len(file_destination.read_all()) == 0
    assert not syslog_ng.is_message_in_console_log("timeout= is not supported")


def test_a_call_to_a_body_that_may_suspend_is_rejected_in_an_expression(config, syslog_ng):
    config.set_raw_config(f"""
@version: {config.get_version()}

filterx "aggregate_in_body" {{
    (status, values) = aggregate(key=($HOST), values={{"cnt": 1}}, timeout=1);
}};

log {{
    source {{ internal(); }};
    filterx {{ $PROGRAM and aggregate_in_body(); }};
}};
""")
    with pytest.raises(Exception):
        syslog_ng.start(config)
    # names the call and the aggregate() that suspends in it
    assert syslog_ng.is_message_in_console_log(
        "Call to a FilterX body that may suspend the evaluation is not allowed here",
    )
    assert syslog_ng.is_message_in_console_log("because of aggregate(key=($HOST)")


def create_body_reference_config(config, port_allocator, second_path_filterx):
    """a named body with aggregate() referenced from a log path, and used by
    a second log path as @second_path_filterx"""
    network_source_1 = config.create_network_source(port=port_allocator(), flags="no-parse")
    network_source_2 = config.create_network_source(port=port_allocator(), flags="no-parse")
    file_destination_1 = config.create_file_destination(file_name="output-1.log", template="'$MSG\n'")
    file_destination_2 = config.create_file_destination(file_name="output-2.log", template="'$MSG\n'")

    config.set_raw_config(f"""
@version: {config.get_version()}

filterx "aggregate_in_body" {{
    input = parse_json($MSG);
    (status, values) = aggregate(key=(input["key"]), values={{"cnt": input["cnt"]}}, timeout=1);
    $MSG = json();
    $MSG.status = status;
    $MSG.values = values;
}};

log {{
    source {{ {render_statement(network_source_1)}; }};
    filterx("aggregate_in_body");
    destination {{ {render_statement(file_destination_1)}; }};
}};

log {{
    source {{ {render_statement(network_source_2)}; }};
    {second_path_filterx}
    destination {{ {render_statement(file_destination_2)}; }};
}};
""")
    return network_source_1, network_source_2, file_destination_1, file_destination_2


@pytest.mark.timing
def test_timeout_replays_in_the_log_path_of_a_referenced_body(config, port_allocator, syslog_ng):
    source_1, source_2, destination_1, destination_2 = create_body_reference_config(
        config, port_allocator, 'filterx("aggregate_in_body");',
    )
    syslog_ng.start(config)

    # the same key: each place has a group of its own
    send_messages(source_1, [{"key": "host-a", "cnt": 7}])
    send_messages(source_2, [{"key": "host-a", "cnt": 3}])

    assert read_results(destination_1, 2) == [
        {"status": "absorbed", "values": {"cnt": 7}},
        {"status": "timeout", "values": {"cnt": 7}},
    ]
    assert read_results(destination_2, 2) == [
        {"status": "absorbed", "values": {"cnt": 3}},
        {"status": "timeout", "values": {"cnt": 3}},
    ]


@pytest.mark.timing
def test_timeout_of_a_body_both_referenced_and_called_replays_in_both(config, port_allocator, syslog_ng):
    source_1, source_2, destination_1, destination_2 = create_body_reference_config(
        config, port_allocator, 'filterx { aggregate_in_body(); };',
    )
    syslog_ng.start(config)

    # the same key: each place has a group of its own
    send_messages(source_1, [{"key": "host-a", "cnt": 7}])
    send_messages(source_2, [{"key": "host-a", "cnt": 3}])

    assert read_results(destination_1, 2) == [
        {"status": "absorbed", "values": {"cnt": 7}},
        {"status": "timeout", "values": {"cnt": 7}},
    ]
    assert read_results(destination_2, 2) == [
        {"status": "absorbed", "values": {"cnt": 3}},
        {"status": "timeout", "values": {"cnt": 3}},
    ]


def create_places_config(config, network_source_1, network_source_2):
    """the same aggregate() at three places: referenced from the first log
    path, and called at two sites of the second one"""
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")

    config.set_raw_config(f"""
@version: {config.get_version()}

filterx "aggregate_in_body" {{
    input = parse_json($MSG);
    (status, values) = aggregate(key=(input["key"]), values={{"cnt": input["cnt"]}}, id="places", timeout=5);
    $MSG = json();
    $MSG.status = status;
    $MSG.values = values;
}};

destination d_file {{ {render_statement(file_destination)}; }};

log {{
    source {{ {render_statement(network_source_1)}; }};
    filterx("aggregate_in_body");
    filterx {{ $MSG.place = "referenced"; }};
    destination(d_file);
}};

log {{
    source {{ {render_statement(network_source_2)}; }};
    filterx {{
        if ($MSG =~ "first-site") {{
            aggregate_in_body();
            $MSG.place = "first";
        }} else {{
            aggregate_in_body();
            $MSG.place = "second";
        }};
    }};
    destination(d_file);
}};
""")
    return file_destination


@pytest.mark.timing
def test_groups_of_a_body_are_separate_at_each_place_and_stay_so_after_a_reload(config, port_allocator, syslog_ng):
    source_1 = config.create_network_source(port=port_allocator(), flags="no-parse")
    source_2 = config.create_network_source(port=port_allocator(), flags="no-parse")

    def send_to_each_place():
        send_messages(source_1, [{"key": "host-a", "cnt": 1}])
        send_messages(
            source_2, [
                {"key": "host-a", "cnt": 10, "site": "first-site"},
                {"key": "host-a", "cnt": 100, "site": "other"},
            ],
        )

    def by_place(results):
        return {result["place"]: (result["status"], result["values"]["cnt"]) for result in results}

    file_destination = create_places_config(config, source_1, source_2)
    syslog_ng.start(config)

    send_to_each_place()
    assert by_place(read_results(file_destination, 3)) == {
        "referenced": ("absorbed", 1), "first": ("absorbed", 10), "second": ("absorbed", 100),
    }

    file_destination = create_places_config(config, source_1, source_2)
    syslog_ng.reload(config)

    send_to_each_place()
    results = read_results(file_destination, 9)[3:]
    assert by_place(results[:3]) == {
        "referenced": ("absorbed", 2), "first": ("absorbed", 20), "second": ("absorbed", 200),
    }
    assert by_place(results[3:]) == {
        "referenced": ("timeout", 2), "first": ("timeout", 20), "second": ("timeout", 200),
    }


def create_call_reload_config(
    config, network_source, preamble="", inner_call="inner();", caller='filterx { %s outer(); $MSG.block = "after"; };',
    in_atomic=False,
):
    """aggregate() two calls deep: the log path calls outer(), which calls
    inner() at one of two sites. @preamble moves the variables of each block
    to other slots"""
    file_destination = config.create_file_destination(file_name="output.log", template="'$MSG\n'")
    aggregate = """
        (status, values) = aggregate(key=(input["key"]), values={"cnt": input["cnt"]}, id="call-reload", timeout=3);
        $MSG = json();
        $MSG.status = status;
        $MSG.values = values;
        $MSG.key = input["key"];
"""
    if in_atomic:
        aggregate = f"if atomic {{ {aggregate} }};"
    if "%s" in caller:
        caller = caller % preamble

    config.set_raw_config(f"""
@version: {config.get_version()}

filterx "inner" {{
    {preamble}
    input = parse_json($MSG);
    {aggregate}
}};

filterx "outer" {{
    {preamble}
    local = "outer";
    if ($MSG =~ "first-site") {{
        inner();
        $MSG.site = "first";
    }} else {{
        {inner_call}
        $MSG.site = "second";
    }};
    $MSG.local = local;
}};

log {{
    source {{ {render_statement(network_source)}; }};
    {caller}
    destination {{ {render_statement(file_destination)}; }};
}};
""")
    return file_destination


@pytest.mark.timing
@pytest.mark.parametrize("in_atomic", [False, True], ids=["plain", "in-atomic"])
@pytest.mark.parametrize(
    "caller, block",
    [('filterx { %s outer(); $MSG.block = "after"; };', {"block": "after"}), ('filterx("outer");', {})],
    ids=["called", "referenced"],
)
def test_timeout_replay_after_a_config_reload_goes_through_the_same_calls(
    config, port_allocator, syslog_ng, caller, block, in_atomic,
):
    network_source = config.create_network_source(port=port_allocator(), flags="no-parse")
    args = {"caller": caller, "in_atomic": in_atomic}
    file_destination = create_call_reload_config(config, network_source, preamble='first = "x"; $second = "y";', **args)
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "first-site", "cnt": 7}, {"key": "other", "cnt": 3}])
    expected = [
        {"values": {"cnt": 7}, "key": "first-site", "site": "first", "local": "outer", **block},
        {"values": {"cnt": 3}, "key": "other", "site": "second", "local": "outer", **block},
    ]
    assert read_results(file_destination, 2) == [{"status": "absorbed", **result} for result in expected]

    file_destination = create_call_reload_config(config, network_source, **args)
    syslog_ng.reload(config)

    results = read_results(file_destination, 4)[2:]
    assert sorted(results, key=lambda result: result["site"]) == [{"status": "timeout", **result} for result in expected]


@pytest.mark.timing
@pytest.mark.parametrize(
    "before, after",
    [
        ({}, {"inner_call": "true;"}),
        ({"in_atomic": True}, {"in_atomic": False}),
        ({"in_atomic": False}, {"in_atomic": True}),
    ],
    ids=["call-gone", "atomic-removed", "atomic-added"],
)
def test_timeout_replay_after_a_config_reload_is_dropped_if_its_calls_or_frames_changed(
    config, port_allocator, syslog_ng, before, after,
):
    network_source = config.create_network_source(port=port_allocator(), flags="no-parse")
    file_destination = create_call_reload_config(config, network_source, **before)
    syslog_ng.start(config)

    send_messages(network_source, [{"key": "other", "cnt": 3}])
    assert read_results(file_destination, 1)[0]["status"] == "absorbed"

    file_destination = create_call_reload_config(config, network_source, **after)
    syslog_ng.reload(config)

    time.sleep(5)
    assert syslog_ng.is_message_in_console_log("FilterX block to resume is not in the configuration anymore")
    assert len(file_destination.read_all()) == 1
