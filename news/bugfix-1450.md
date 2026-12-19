`filterx`: Fixed `includes()`, `startswith()` and `endswith()` with a constant list needle: a block with several such
calls could fail at startup with "Reached maximum error stack size", and every match left a stale error behind.
