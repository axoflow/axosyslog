`network()`, `syslog()`: Added the `connections()` option to load balance between multiple connections

The destination opens the given number of connections to the server, each with its own queue, and spreads the
messages between them: round-robin in runs of `batch-size()`, or with `partition-key()` the messages of the same key
use the same connection and keep their order. It cannot be combined with `failover()` or a fixed `localport()`.
