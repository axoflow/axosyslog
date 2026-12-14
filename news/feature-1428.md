`syslog-parser`: Parse TAI64N timestamps written by daemontools `multilog` and `tai64n`

A leading `@4000000063c41f2b1b2a7e4c` label is now recognized as the timestamp of an RFC3164 message. Combine it
with `flags(no-hostname, no-parse-program)` to parse multilog files. The new `parse_tai64n()` FilterX function
converts such a label into a `datetime`.
