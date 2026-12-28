`syslog-ng`: Added the host ID to the `syslog-ng starting up` message, and a new `syslogng_info` metric

The value of `syslogng_info` is always 1, its `package`, `version` and `host_id` labels identify the instance. The host
ID is the same value as `$HOSTID`.
