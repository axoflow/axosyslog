`ehttp()`, `elasticsearch-bulk()` sources: `tls()` now enables HTTPS on its own, `transport(tls)` is no longer needed.

`transport()` only accepts `tcp` and `tls`: other values, which were silently accepted as plain HTTP, now fail at
startup.
