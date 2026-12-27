`filterx`: Lowered the CPU cost of `filterx` blocks in a destination that is the last element of a nested `log {}`, a
junction or an `if`/`else` branch: they no longer copy the variables set before it.
