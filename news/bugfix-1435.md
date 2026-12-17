`ehttp()` and `elasticsearch-bulk()` sources: enforce `log-msg-size()` per message

Messages larger than `log-msg-size()` (defaulting to the global
`log-msg-size()`) are now trimmed to that size, like in the `kafka()` source.
Raise `log-msg-size()` on the source to accept larger documents.
