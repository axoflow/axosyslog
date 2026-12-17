`mqtt()` source: add `log-msg-size()` option

Payloads larger than `log-msg-size()` (defaulting to the global
`log-msg-size()`) are now trimmed to that size, and the topic stored in
`${MQTT_TOPIC}` is capped at 4096 bytes.
