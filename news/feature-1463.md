`filterx`: Lowered the CPU cost of `filterx` blocks that follow an `if`/`else` or a junction: they no longer copy the
variables set before it once no other branch can need them.
