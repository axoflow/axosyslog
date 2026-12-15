`kafka()` source: add `log-msg-size()` option

Records larger than `log-msg-size()` (defaulting to the global `log-msg-size()`) are now trimmed to that size.
