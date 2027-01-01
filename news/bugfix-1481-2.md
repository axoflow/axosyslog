`disk-buffer()`: Damaged messages in the disk-buffer file are now replaced with a placeholder

They were skipped, which could lose or repeat the messages around them with `reliable(yes)`, and caused an endless loop
in destinations that use a partition key for their workers. The placeholder is sent by `syslog-ng`, it has the position
of the damaged message, and `syslogng_disk_queue_damaged_events_total` counts them.
