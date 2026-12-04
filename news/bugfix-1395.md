`log`: Fixed `flags(destination-failover)` with an `if (filter) {} else {}`: when the destination in the `if` branch
was unreachable, a `flags(fallback)` log statement got a copy of the message too, and when that destination filtered
the message out, the message was lost instead of failing over.

A destination that delivers nowhere (e.g. an empty `destination {}`) no longer counts as a delivery, so an unreachable
destination after it fails over as expected. An unreachable destination no longer triggers a `flags(fallback)` branch
inside a failover alternative, the next alternative gets the message instead.
