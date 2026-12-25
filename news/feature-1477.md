`network()`, `syslog()`: `$TRANSPORT` contains the detected transport with `transport(auto)`

It was always `bsdsyslog+auto` or `rfc5424+auto`, now it is `bsdsyslog+tls` or `rfc6587` for example. Update your
configuration if it depends on the old values.
