`network()`: Added the `multi-line-mode()`, `multi-line-prefix()`, `multi-line-garbage()` and `multi-line-timeout()`
options for transports that carry newline separated text, such as `tcp` and `tls`.

`multi-line-timeout()` without `multi-line-mode()` is now a startup error in `file()` too, instead of being silently
ignored. In `group-lines()`, `multi-line-timeout()` is an alias of `timeout()`.
