`disk-buffer()`: Fixed reopening a disk-buffer file at every reload

This affected the first queue of destinations with `reliable(yes)`, if `flow-control-window-bytes()` was not set. No
messages were lost.
