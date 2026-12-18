#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 firmansyahgavine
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
import uuid
from abc import ABC
from abc import abstractmethod

import paho.mqtt.client as mqtt
from axosyslog_light.common.blocking import wait_until_true_custom
from tenacity import retry
from tenacity import stop_after_delay
from tenacity import wait_fixed

logger = logging.getLogger(__name__)


class MqttBrokerExecutor(ABC):
    """A real Mosquitto broker for mqtt() light tests.

    The broker listens on an allocated localhost port, so parallel
    testcases do not collide.  It is started without a config file, in
    mosquitto's local only mode (loopback listeners, anonymous access, no
    persistence): Ubuntu's AppArmor profile for /usr/sbin/mosquitto only
    lets it read configs under /etc/mosquitto/, and it applies in
    privileged containers, like the CI one.  Publishing and subscribing
    from the tests goes through paho-mqtt.
    """

    def __init__(self) -> None:
        self.process = None
        self.hostname = "127.0.0.1"
        self.port = None

    @property
    def address(self) -> str:
        return f"tcp://{self.hostname}:{self.port}"

    def start(self, port: int) -> None:
        self.port = port
        self.process = self._start_server()
        self.wait_for_server_start()
        logger.info("Mosquitto broker started with PID: %s on %s", self.process.pid, self.address)

    @retry(wait=wait_fixed(0.1), reraise=True, stop=stop_after_delay(10))
    def wait_for_server_start(self) -> None:
        client = self._create_client("probe")
        try:
            client.connect(self.hostname, self.port, keepalive=5)
        except Exception as e:
            raise RuntimeError("Mosquitto broker is not ready yet.") from e
        finally:
            client.disconnect()

    def _create_client(self, role: str) -> mqtt.Client:
        client_id = f"axosyslog-light-{role}-{uuid.uuid4().hex[:8]}"
        return mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id)

    def publish(self, topic: str, payload: str) -> None:
        client = self._create_client("publisher")
        client.connect(self.hostname, self.port, keepalive=5)
        try:
            client.loop_start()
            info = client.publish(topic, payload, qos=1)
            info.wait_for_publish(timeout=10)
            if not info.is_published():
                raise RuntimeError(f"Failed to publish to topic {topic!r}.")
        finally:
            client.loop_stop()
            client.disconnect()

    def subscribe(self, topic: str) -> "MqttSubscription":
        """Start collecting messages on `topic` in the background.

        The subscription is active before this returns, so callers can
        subscribe first and only then trigger the publisher (for example
        by starting syslog-ng with a generator source).
        """
        return MqttSubscription(self, topic)

    @abstractmethod
    def _start_server(self):
        ...

    @abstractmethod
    def stop(self) -> None:
        ...


class MqttSubscription:
    def __init__(self, broker: MqttBrokerExecutor, topic: str) -> None:
        self._topic = topic
        self._messages = []
        self._lock = threading.Lock()
        self._subscribed = threading.Event()
        self._subscribe_mid = None

        def on_connect(client, _userdata, _flags, reason_code, _properties):
            if reason_code != 0:
                return
            result, mid = client.subscribe(topic, qos=1)
            if result == mqtt.MQTT_ERR_SUCCESS:
                self._subscribe_mid = mid

        def on_subscribe(_client, _userdata, mid, _reason_codes, _properties):
            # Only the broker's SUBACK proves the subscription is active;
            # a queued SUBSCRIBE packet does not.
            if mid == self._subscribe_mid:
                self._subscribed.set()

        def on_message(_client, _userdata, message):
            with self._lock:
                self._messages.append(
                    (message.topic, message.payload.decode("utf-8", errors="replace")),
                )

        self._client = broker._create_client("subscriber")
        self._client.on_connect = on_connect
        self._client.on_subscribe = on_subscribe
        self._client.on_message = on_message
        self._client.connect(broker.hostname, broker.port, keepalive=5)
        self._client.loop_start()
        if not self._subscribed.wait(timeout=10):
            self.close()
            raise RuntimeError(f"Failed to subscribe to topic {topic!r}.")

    def wait_for_messages(self, count: int = 1, timeout: float = 20) -> list:
        def enough_messages():
            with self._lock:
                return len(self._messages) >= count

        if wait_until_true_custom(enough_messages, timeout=timeout):
            with self._lock:
                return list(self._messages)
        with self._lock:
            messages = list(self._messages)
        raise RuntimeError(
            f"Timed out waiting for {count} message(s) on topic {self._topic!r}, got {messages!r}.",
        )

    def close(self) -> None:
        self._client.loop_stop()
        self._client.disconnect()
        # The callbacks close over self, a reference cycle that keeps the
        # client alive until the next garbage collection. paho closes its
        # internal socket pair only when the client is freed, and the next
        # testcase's setup fails on that open socket, so break the cycle.
        self._client.on_connect = None
        self._client.on_subscribe = None
        self._client.on_message = None
