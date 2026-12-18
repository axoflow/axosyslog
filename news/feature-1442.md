`network()`, `syslog()`, `http()`, `kafka()`: count and tag truncated messages

Messages trimmed or split at `log-msg-size()` are counted in `input_transport_errors_total{reason="message-truncated"}`
and tagged with `message.truncated`. `kafka()` source metrics lose the `group_id` label and gain `bootstrap_servers`.
