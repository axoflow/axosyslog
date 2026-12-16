#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Andras Mitzki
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
"""
Light test for the bookmarks of the kafka() source's local persist store.

Each kafka() source must keep its own bookmark of a topic partition. When two
sources share one, a source that starts later continues from the other one's
position instead of its own.
"""
from pathlib import Path

UNREACHABLE_BROKER = "127.0.0.1:1"
TOPIC = "my-topic"
PARTITION = "0"
SOURCE_NAMES = ["s_kafka_a", "s_kafka_b"]


def _two_kafka_sources_config(version):
    return f"""@version: {version}

source s_kafka_a {{
  kafka(
    topic("{TOPIC}" => "{PARTITION}")
    bootstrap-servers("{UNREACHABLE_BROKER}")
    persist-store("local")
  );
}};

source s_kafka_b {{
  kafka(
    topic("{TOPIC}" => "{PARTITION}")
    bootstrap-servers("{UNREACHABLE_BROKER}")
    persist-store("local")
  );
}};

destination d_file {{
  file("output.log");
}};

log {{
  source(s_kafka_a);
  source(s_kafka_b);
  destination(d_file);
}};
"""


def bookmark_count_of(persist_path, topic_partition):
    return Path(persist_path).read_bytes().count(topic_partition.encode())


def validate_bookmarks_kept_per_source(persist_path):
    topic_partition = f"{TOPIC}#{PARTITION}"
    bookmark_count = bookmark_count_of(persist_path, topic_partition)
    assert bookmark_count == len(SOURCE_NAMES), (
        f"{len(SOURCE_NAMES)} sources read {topic_partition}, "
        f"but the persist file holds {bookmark_count} bookmark(s) for it"
    )


def test_local_bookmarks_are_kept_per_source(config, syslog_ng):
    config.set_raw_config(_two_kafka_sources_config(config.get_version()))

    syslog_ng.start(config)
    syslog_ng.stop()

    validate_bookmarks_kept_per_source(syslog_ng.instance_paths.get_persist_path())
