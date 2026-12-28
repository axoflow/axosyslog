`syslog-ng`: Added a new `syslogng_config_info` metric about the running configuration

Its value is always 1, the `id` label is the value of `@config-id`, and `hash` is the hash of the configuration. These
are the same as in the output of `syslog-ng-ctl config --id`.
