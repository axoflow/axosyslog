`disk-buffer()`: Fixed losing messages that were received after recovering from a sudden power loss

If the end of the disk-buffer file was missing after a power loss, new messages were stored after the missing part and
the whole file was dropped later. The missing part is now detected at startup, and lost messages are counted as
`dropped`. This check is skipped after a clean shutdown, so the filesystem of the disk-buffer files is now synced at
startup and shutdown.
