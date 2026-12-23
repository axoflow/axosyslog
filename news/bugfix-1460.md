`filterx`: Fixed `isset()` leaving errors behind when the value is not set. They were reported along with a later,
unrelated error of the same `filterx` block, both in the debug log and in `failure_info()`.
