`disk-buffer()`: Added the `fsync()` option to survive a sudden power loss

With `disk-buffer(reliable(yes) fsync(yes))` messages are synced to the disk before they are acknowledged. It is off by
default, as it needs at least two syncs per message, which can be slow.
