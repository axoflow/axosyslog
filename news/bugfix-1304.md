`group-lines()`: Fixed two crashes: one on the first message when `multi-line-mode()` was not set, and a heap
corruption when a group was closed by its `timeout()`.

`multi-line-mode()` is now mandatory, and `group-lines()` refuses to start without it.
