`syslog-ng`: Default allocator tuning: when running with jemalloc, syslog-ng now uses larger slabs for the 1-4 KiB size
classes; with glibc malloc it raises the trim threshold to 16 MiB, which avoids repeated page faults under load. The
environment (`MALLOC_CONF`, `GLIBC_TUNABLES`) still takes precedence.
