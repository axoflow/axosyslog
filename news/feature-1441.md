`network()`, `syslog()`: `trim-large-messages()` now defaults to `yes`

An RFC6587 framed message larger than `log-msg-size()` is now trimmed instead of closing the connection, which could
block a sender that keeps resending it. `splunk-s2s()` trims oversized events too. Use `trim-large-messages(no)` for
the old behavior.
