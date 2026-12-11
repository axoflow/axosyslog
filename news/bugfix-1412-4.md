`syslog-format`: Fixed a potential crash when parsing an invalid UTF-8 message with
`flags(no-parse, sanitize-utf8)` enabled.
The sanitizer now uses a bounded, pooled buffer regardless of message size.
