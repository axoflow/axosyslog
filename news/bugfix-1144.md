`disk-buffer()`: Fixed message loss at shutdown: `network()`, `syslog()`, `file()`, `pipe()` and `program()` no longer
flush the whole disk-buffer into the connection before exiting, so unsent messages stay on disk. A reload no longer
flushes their queue either. Threaded destinations now send their memory queue at shutdown, and `http()`, `redis()` and
`opentelemetry()` send their pending batch on reload.
