`network()`, `syslog()` destinations: Fixed a crash at reload and shutdown with `transport(splunk-s2s)` or
`transport(altp)` and no `port()`.

The `address` label of their metrics now shows the default port of the protocol (e.g. `9997` instead of `514`).
The name of their disk-buffer changes the same way, so messages left in the old one are not picked up after upgrading.
