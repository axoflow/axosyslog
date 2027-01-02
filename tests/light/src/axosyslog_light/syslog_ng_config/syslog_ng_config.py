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
import logging
import typing

from axosyslog_light.common.file import File
from axosyslog_light.common.operations import cast_to_list
from axosyslog_light.driver_io.s3.s3_io import S3Client
from axosyslog_light.syslog_ng_config import stringify
from axosyslog_light.syslog_ng_config.renderer import ConfigRenderer
from axosyslog_light.syslog_ng_config.statement_group import StatementGroup
from axosyslog_light.syslog_ng_config.statements import ArrowedOptions
from axosyslog_light.syslog_ng_config.statements.destinations.arrow_flight_destination import ArrowFlightDestination
from axosyslog_light.syslog_ng_config.statements.destinations.bigquery_destination import BigQueryDestination
from axosyslog_light.syslog_ng_config.statements.destinations.clickhouse_destination import ClickhouseDestination
from axosyslog_light.syslog_ng_config.statements.destinations.example_destination import ExampleDestination
from axosyslog_light.syslog_ng_config.statements.destinations.file_destination import FileDestination
from axosyslog_light.syslog_ng_config.statements.destinations.http_destination import HttpDestination
from axosyslog_light.syslog_ng_config.statements.destinations.network_destination import NetworkDestination
from axosyslog_light.syslog_ng_config.statements.destinations.opentelemetry_destination import OpenTelemetryDestination
from axosyslog_light.syslog_ng_config.statements.destinations.python_destination import PythonDestination
from axosyslog_light.syslog_ng_config.statements.destinations.s3_destination import S3Destination
from axosyslog_light.syslog_ng_config.statements.destinations.snmp_destination import SnmpDestination
from axosyslog_light.syslog_ng_config.statements.destinations.sql_destination import SqlDestination
from axosyslog_light.syslog_ng_config.statements.destinations.unix_dgram_destination import UnixDgramDestination
from axosyslog_light.syslog_ng_config.statements.destinations.unix_stream_destination import UnixStreamDestination
from axosyslog_light.syslog_ng_config.statements.filters.filter import Filter
from axosyslog_light.syslog_ng_config.statements.filters.filter import Match
from axosyslog_light.syslog_ng_config.statements.filters.filter import RateLimit
from axosyslog_light.syslog_ng_config.statements.filterx.filterx import FilterX
from axosyslog_light.syslog_ng_config.statements.logpath.log_context_scl_block import LogContextSclBlock
from axosyslog_light.syslog_ng_config.statements.logpath.logpath import LogPath
from axosyslog_light.syslog_ng_config.statements.logpath.logpath_if import LogPathIf
from axosyslog_light.syslog_ng_config.statements.parsers.db_parser import DBParser
from axosyslog_light.syslog_ng_config.statements.parsers.parser import Parser
from axosyslog_light.syslog_ng_config.statements.rewrite.rewrite import CreditCardHash
from axosyslog_light.syslog_ng_config.statements.rewrite.rewrite import CreditCardMask
from axosyslog_light.syslog_ng_config.statements.rewrite.rewrite import Set
from axosyslog_light.syslog_ng_config.statements.rewrite.rewrite import SetPri
from axosyslog_light.syslog_ng_config.statements.rewrite.rewrite import SetTag
from axosyslog_light.syslog_ng_config.statements.sources.ehttp_source import EHttpSource
from axosyslog_light.syslog_ng_config.statements.sources.example_msg_generator_source import ExampleMsgGeneratorSource
from axosyslog_light.syslog_ng_config.statements.sources.example_random_generator_source import ExampleRandomGeneratorSource
from axosyslog_light.syslog_ng_config.statements.sources.file_source import FileSource
from axosyslog_light.syslog_ng_config.statements.sources.inner_source import InnerSource
from axosyslog_light.syslog_ng_config.statements.sources.internal_source import InternalSource
from axosyslog_light.syslog_ng_config.statements.sources.network_source import NetworkSource
from axosyslog_light.syslog_ng_config.statements.sources.opentelemetry_source import OpenTelemetrySource
from axosyslog_light.syslog_ng_config.statements.sources.pipe_source import PipeSource
from axosyslog_light.syslog_ng_config.statements.sources.splunk_s2s_source import SplunkS2SSource
from axosyslog_light.syslog_ng_config.statements.sources.syslog_source import SyslogSource
from axosyslog_light.syslog_ng_config.statements.sources.unix_dgram_source import UnixDgramSource
from axosyslog_light.syslog_ng_config.statements.sources.unix_stream_source import UnixStreamSource
from axosyslog_light.syslog_ng_config.statements.sources.webhook_source import WebhookJsonSource
from axosyslog_light.syslog_ng_config.statements.sources.webhook_source import WebhookSource
from axosyslog_light.syslog_ng_config.statements.sources.wildcard_file_source import WildcardFileSource
from axosyslog_light.syslog_ng_config.statements.template.template import Template
from axosyslog_light.syslog_ng_config.statements.template.template import TemplateFunction
from axosyslog_light.syslog_ng_ctl.legacy_stats_handler import LegacyStatsHandler
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import MetricFilter
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import PrometheusStatsHandler
from axosyslog_light.syslog_ng_ctl.prometheus_stats_handler import Sample


logger = logging.getLogger(__name__)


class SyslogNgConfig(object):
    def __init__(
        self,
        config_version: str,
        stats_handler: LegacyStatsHandler,
        prometheus_stats_handler: PrometheusStatsHandler,
        teardown,
    ) -> None:
        self._raw_config = None
        self._syslog_ng_config = {
            "version": config_version,
            "includes": [],
            "global_options": {},
            "preamble": "",
            "templates": [],
            "statement_groups": [],
            "logpath_groups": [],
        }
        self._stats_handler = stats_handler
        self._prometheus_stats_handler = prometheus_stats_handler
        self.__implicit_statement_groups: typing.Dict[int, StatementGroup] = {}
        self.teardown = teardown
        self.filterx_jit_enabled = None

    stringify = staticmethod(stringify)

    @property
    def stats_handler(self) -> LegacyStatsHandler:
        return self._stats_handler

    @property
    def prometheus_stats_handler(self) -> PrometheusStatsHandler:
        return self._prometheus_stats_handler

    def arrowed_options(self, *args, **kwargs):
        return ArrowedOptions(*args, **kwargs)

    def set_raw_config(self, raw_config):
        self._raw_config = raw_config

    def write_config(self, config_path):
        if self._raw_config:
            rendered_config = self._raw_config
        else:
            rendered_config = ConfigRenderer(self._syslog_ng_config).get_rendered_config()

        if len(rendered_config) > 0:
            if self.filterx_jit_enabled:
                rendered_config += "\noptions { filterx-jit(yes); };\n"
            else:
                rendered_config += "\noptions { filterx-jit(no); };\n"

        logger.info("Generated syslog-ng config\n{}\n".format(rendered_config))

        syslog_ng_config_file = File(config_path)
        syslog_ng_config_file.write_content_and_close(rendered_config)

    def set_version(self, version):
        self._syslog_ng_config["version"] = version

    def get_version(self):
        return self._syslog_ng_config["version"]

    def add_include(self, include):
        self._syslog_ng_config["includes"].append(include)

    def update_global_options(self, **options):
        self._syslog_ng_config["global_options"].update(options)

    def add_preamble(self, preamble):
        self._syslog_ng_config["preamble"] += "\n" + preamble

    def add_template(self, template):
        self._syslog_ng_config["templates"].append(template)

    def create_file_source(self, **options):
        file_source = FileSource(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(file_source.close_file)
        return file_source

    def create_wildcard_file_source(self, **options):
        wildcard_file_source = WildcardFileSource(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(wildcard_file_source.close_files)
        return wildcard_file_source

    def create_unix_dgram_source(self, **options):
        unix_dgram_source = UnixDgramSource(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(unix_dgram_source.close_socket)
        return unix_dgram_source

    def create_unix_stream_source(self, **options):
        unix_stream_source = UnixStreamSource(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(unix_stream_source.close_socket)
        return unix_stream_source

    def create_pipe_source(self, **options):
        pipe_source = PipeSource(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(pipe_source.close_file)
        return pipe_source

    def create_example_msg_generator_source(self, **options):
        return ExampleMsgGeneratorSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_example_random_generator_source(self, **options):
        return ExampleRandomGeneratorSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_internal_source(self, **options):
        return InternalSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_network_source(self, **options):
        return NetworkSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_splunk_s2s_source(self, **options):
        return SplunkS2SSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_syslog_source(self, **options):
        return SyslogSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_opentelemetry_source(self, **options):
        return OpenTelemetrySource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_webhook_source(self, **options):
        return WebhookSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_ehttp_source(self, **options):
        return EHttpSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_webhook_json_source(self, **options):
        return WebhookJsonSource(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_rewrite_set(self, template, **options):
        return Set(template, **options)

    def create_rewrite_set_tag(self, tag, **options):
        return SetTag(tag, **options)

    def create_rewrite_set_pri(self, pri, **options):
        return SetPri(pri, **options)

    def create_template(self, template, **options):
        return Template(template, **options)

    def create_template_function(self, template, **options):
        return TemplateFunction(template, **options)

    def create_filterx(self, code: str):
        return FilterX(code)

    def create_filter(self, expr=None, **options):
        return Filter("", self._stats_handler, self._prometheus_stats_handler, [expr] if expr else [], **options)

    def create_rate_limit_filter(self, **options):
        return RateLimit(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_match_filter(self, **options):
        return Match(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_app_parser(self, **options):
        return Parser("app-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_checkpoint_parser(self, **options):
        return Parser("checkpoint-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_panos_parser(self, **options):
        return Parser("panos-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_regexp_parser(self, **options):
        return Parser("regexp-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_csv_parser(self, **options):
        return Parser("csv-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_metrics_probe(self, **options):
        return Parser("metrics_probe", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_map_value_pairs_parser(self, **options):
        return Parser("map-value-pairs", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_python_parser(self, **options):
        return Parser("python", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_syslog_parser(self, **options):
        return Parser("syslog-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_sdata_parser(self, **options):
        return Parser("sdata-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_group_lines_parser(self, **options):
        return Parser("group-lines", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_cisco_parser(self, **options):
        return Parser("cisco-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_mariadb_audit_parser(self, **options):
        return Parser("mariadb-audit-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_postgresql_csvlog_parser(self, **options):
        return Parser("postgresql-csvlog-parser", self._stats_handler, self._prometheus_stats_handler, **options)

    def create_file_destination(self, **options):
        file_destination = FileDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(file_destination.close_file)
        return file_destination

    def create_example_destination(self, **options):
        example_destination = ExampleDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(example_destination.close_file)
        return example_destination

    def create_snmp_destination(self, **options):
        return SnmpDestination(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_python_destination(self, **options):
        return PythonDestination(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_sql_destination(self, **options):
        return SqlDestination(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_opentelemetry_destination(self, **options):
        return OpenTelemetryDestination(self._stats_handler, self._prometheus_stats_handler, **options)

    def create_network_destination(self, **options):
        network_destination = NetworkDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(network_destination.stop_listener)
        return network_destination

    def create_unix_dgram_destination(self, **options):
        unix_dgram_destination = UnixDgramDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(unix_dgram_destination.stop_listener)
        return unix_dgram_destination

    def create_unix_stream_destination(self, **options):
        unix_stream_source = UnixStreamDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        self.teardown.register(unix_stream_source.stop_listener)
        return unix_stream_source

    def create_arrow_flight_destination(self, **options):
        arrow_flight_destination = ArrowFlightDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        # Register after syslog_ng.stop so the listener is shut down only after
        # syslog-ng disconnects; do_put() otherwise blocks waiting for DoneWriting.
        self.teardown.register_process_stop_callback(arrow_flight_destination.stop_listener)
        return arrow_flight_destination

    def create_bigquery_destination(self, **options):
        bigquery_destination = BigQueryDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        # Register after syslog_ng.stop so the listener is shut down only after
        # syslog-ng disconnects; the AppendRows handler otherwise blocks.
        self.teardown.register_process_stop_callback(bigquery_destination.stop_listener)
        return bigquery_destination

    def create_http_destination(self, port: int, **options):
        http_destination = HttpDestination(self._stats_handler, self._prometheus_stats_handler, port, **options)
        self.teardown.register(http_destination.stop_listener)
        return http_destination

    def create_clickhouse_destination(self, **options):
        clickhouse_destination = ClickhouseDestination(self._stats_handler, self._prometheus_stats_handler, **options)
        return clickhouse_destination

    def create_s3_destination(self, s3_server, bucket, **options):
        options.setdefault("url", s3_server.endpoint_url)
        options.setdefault("access_key", s3_server.access_key)
        options.setdefault("secret_key", s3_server.secret_key)
        options.setdefault("region", s3_server.region)
        s3_client = S3Client(
            endpoint_url=s3_server.endpoint_url,
            access_key=options["access_key"],
            secret_key=options["secret_key"],
            region=options["region"],
        )
        return S3Destination(self._stats_handler, self._prometheus_stats_handler, s3_client, bucket=bucket, **options)

    def create_db_parser(self, config, **options):
        return DBParser(self._stats_handler, self._prometheus_stats_handler, config, **options)

    def create_rewrite_credit_card_mask(self, **options):
        return CreditCardMask(**options)

    def create_rewrite_credit_card_hash(self, **options):
        return CreditCardHash(**options)

    def create_logpath(self, name=None, statements=None, flags=None):
        logpath = self.__create_logpath_with_conversion(name, statements, flags)
        self._syslog_ng_config["logpath_groups"].append(logpath)
        return logpath

    def create_inner_logpath(self, name=None, statements=None, flags=None):
        inner_logpath = self.__create_logpath_with_conversion(name, statements, flags)
        return inner_logpath

    def create_logpath_if(
        self,
        if_elif_blocks: typing.List[typing.List[typing.Any]],
        else_block: typing.Optional[typing.List[typing.Any]] = None,
    ) -> LogPathIf:
        if_elif_converted = [list(map(self.__create_statement_group_if_needed, cast_to_list(block))) for block in if_elif_blocks]
        else_converted = list(map(self.__create_statement_group_if_needed, cast_to_list(else_block))) if else_block else None
        return LogPathIf(if_elif_converted, else_converted)

    def create_statement_group(self, statements):
        statement_group = StatementGroup(statements)
        self._syslog_ng_config["statement_groups"].append(statement_group)
        return statement_group

    def create_inner_source(self, statements):
        statement_groups = [self.__create_statement_group_if_needed(s) for s in cast_to_list(statements)]
        return InnerSource(statement_groups)

    def __create_statement_group_if_needed(self, item):
        if isinstance(item, (StatementGroup, LogPath, LogPathIf, FilterX, LogContextSclBlock, InnerSource)):
            return item
        else:
            item_id = id(item)
            group = self.__implicit_statement_groups.get(item_id)
            if group is None:
                group = self.__implicit_statement_groups[item_id] = self.create_statement_group(item)
            return group

    def __create_logpath_with_conversion(self, name, items, flags):
        return self.__create_logpath_group(
            name,
            map(self.__create_statement_group_if_needed, cast_to_list(items)),
            flags,
        )

    def __create_logpath_group(self, name=None, statements=None, flags=None):
        logpath = LogPath(self._prometheus_stats_handler, name)
        if statements:
            logpath.add_groups(statements)
        if flags:
            logpath.add_flags(cast_to_list(flags))
        return logpath

    def get_prometheus_samples(self, metric_filter: typing.List[MetricFilter]) -> typing.List[Sample]:
        return self.prometheus_stats_handler.get_samples(metric_filter)
