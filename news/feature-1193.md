`filterx`: add the `aggregate()` function

`aggregate(key=, values=, timeout=, [close=], [aggregators=], [id=])` groups messages by `key` and merges each
message's `values` dict into a per-key running total, returning it once the group is closed explicitly (via
`close=`) or times out (via `timeout=`, in seconds). Per-field merge behavior is configurable through
`aggregators=`: `sum`, `count`, `min`, `max`, `average`, `replace`, plus `_as_number` variants of the numeric
ones that coerce non-numeric input (e.g. a string field) into a number instead of failing to merge past the
first message.

Typical uses: reassembling a Cisco ISE event that arrives as several syslog fragments back into a single
message, or squashing repeated firewall DROP log lines from the same retried connection attempt (e.g. TCP SYN
retransmits to a closed port) into one summary line with aggregated packet and byte counters.

If an aggregator cannot merge a message's value into the group (e.g. `sum` receiving a `null`), `aggregate()`
fails for that message and discards the whole aggregation context of that key, cancelling its timeout: the
next message for the same key starts a fresh group.

By default, a configuration reload discards the open groups. Set `id=` to a unique name to keep them: messages arriving
after the reload are added to the same groups, and the `timeout=` of each group starts again. A timeout continues in the
new configuration. If the FilterX block is not at the same place in there anymore, the group is dropped with a warning
when it times out.

`aggregate()` can only be used as a statement, as the right hand side of an `=` assignment, or as the condition of an
`if`. The same goes for a call to a named FilterX body that uses `aggregate()`. Anywhere else (e.g. as an operand or a
function argument) it is a configuration error: assign the result to a variable first.

A named FilterX body with `aggregate()` can be used at several places (referenced from log paths or called from other
FilterX blocks). Each place has its own groups, even for the same `key`, and a timeout continues at the place where the
messages of the group were received.
