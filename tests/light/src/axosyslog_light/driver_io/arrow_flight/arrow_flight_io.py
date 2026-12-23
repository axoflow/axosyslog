#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Axoflow
# Copyright (c) 2026 Attila Szakacs <attila.szakacs@axoflow.com>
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
import threading
import typing

import pyarrow as pa
import pyarrow.flight as flight
from axosyslog_light.helpers.tls.certificate_generator import TLSCertificates
from tenacity import retry
from tenacity import stop_after_delay
from tenacity import wait_fixed

logger = logging.getLogger(__name__)


class _FlightServer(flight.FlightServerBase):
    def __init__(self, location, **tls_options):
        super().__init__(location, **tls_options)
        self._tables = {}
        self._stream_counts = {}
        self._batch_counts = {}
        self._lock = threading.Lock()
        self._close_stream_after_next_chunk = False
        self._error = None
        self._hang = False
        self._release = threading.Event()

    def list_flights(self, context, criteria):
        return iter([])

    def do_put(self, context, descriptor, reader, writer):
        key = descriptor.path[0].decode() if descriptor.path else "default"
        with self._lock:
            self._stream_counts[key] = self._stream_counts.get(key, 0) + 1
        for chunk in reader:
            if self._error is not None:
                raise self._error
            if self._hang:
                # Hold the stream open without acking until released, so the client's timeout() fires.
                self._release.wait(timeout=30)
                return
            new_table = pa.Table.from_batches([chunk.data])
            with self._lock:
                existing = self._tables.get(key)
                self._tables[key] = pa.concat_tables([existing, new_table]) if existing is not None else new_table
                self._batch_counts[key] = self._batch_counts.get(key, 0) + 1
            writer.write(b"")
            if self._close_stream_after_next_chunk:
                self._close_stream_after_next_chunk = False
                raise flight.FlightUnavailableError("graceful server shutdown")

    def request_close_stream_after_next_chunk(self):
        self._close_stream_after_next_chunk = True

    def set_error(self, error):
        self._error = error

    def clear_error(self):
        self._error = None

    def start_hanging(self):
        self._release.clear()
        self._hang = True

    def stop_hanging(self):
        self._hang = False
        self._release.set()

    def get_table(self, key):
        with self._lock:
            return self._tables.get(key)

    def get_stream_count(self, key):
        with self._lock:
            return self._stream_counts.get(key, 0)

    def get_batch_count(self, key):
        with self._lock:
            return self._batch_counts.get(key, 0)


class ArrowFlightIO():
    def __init__(
        self,
        port: int,
        host: str = "0.0.0.0",
        tls_certificates: typing.Optional[TLSCertificates] = None,
        verify_client: bool = False,
    ) -> None:
        self.__port = port
        self.__host = host
        self.__tls_certificates = tls_certificates
        self.__verify_client = verify_client
        self.__server = None
        self.__thread = None

    def start_listener(self) -> None:
        self.__server = _FlightServer(f"{self.__scheme}://{self.__host}:{self.__port}", **self.__server_tls_options())
        self.__thread = threading.Thread(target=self.__server.serve, daemon=True)
        self.__thread.start()
        self.__wait_for_server_start()
        logger.info("Arrow Flight server started on port %d", self.__port)

    @property
    def __scheme(self) -> str:
        return "grpc+tls" if self.__tls_certificates else "grpc"

    def __server_tls_options(self) -> dict:
        certs = self.__tls_certificates
        if certs is None:
            return {}
        options = {"tls_certificates": [(certs.server_cert.read_bytes(), certs.server_key.read_bytes())]}
        if self.__verify_client:
            options.update({"verify_client": True, "root_certificates": certs.ca_cert.read_bytes()})
        return options

    def __client_tls_options(self) -> dict:
        certs = self.__tls_certificates
        if certs is None:
            return {}
        return {
            "tls_root_certs": certs.ca_cert.read_bytes(),
            "cert_chain": certs.client_cert.read_bytes(),
            "private_key": certs.client_key.read_bytes(),
        }

    def stop_listener(self) -> None:
        if self.__server is None:
            return
        self.__server.shutdown()
        self.__thread.join(timeout=5)
        self.__server = None
        self.__thread = None
        logger.info("Arrow Flight server stopped")

    def close_stream_after_next_request(self) -> None:
        if self.__server is None:
            return
        self.__server.request_close_stream_after_next_chunk()

    def respond_with_error(self, error) -> None:
        if self.__server is None:
            return
        self.__server.set_error(error)

    def stop_responding_with_error(self) -> None:
        if self.__server is None:
            return
        self.__server.clear_error()

    def start_hanging(self) -> None:
        if self.__server is None:
            return
        self.__server.start_hanging()

    def stop_hanging(self) -> None:
        if self.__server is None:
            return
        self.__server.stop_hanging()

    @retry(wait=wait_fixed(0.1), reraise=True, stop=stop_after_delay(10))
    def __wait_for_server_start(self):
        client = flight.connect(f"{self.__scheme}://localhost:{self.__port}", **self.__client_tls_options())
        list(client.list_flights())

    def read_logs(self, path: str) -> list:
        table = self.__server.get_table(path)
        if table is None:
            return []
        col_dict = table.to_pydict()
        return [dict(zip(col_dict.keys(), vals)) for vals in zip(*col_dict.values())]

    def read_log(self, path: str) -> dict:
        return self.read_logs(path)[0]

    def get_row_count(self, path: str) -> int:
        table = self.__server.get_table(path)
        return table.num_rows if table is not None else 0

    def get_stream_count(self, path: str) -> int:
        return self.__server.get_stream_count(path)

    def get_batch_count(self, path: str) -> int:
        return self.__server.get_batch_count(path)
