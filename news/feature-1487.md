`filterx`: Lowered the CPU cost of using variables across multiple `filterx` blocks of a log path

Blocks that only read variables no longer copy or move them from the earlier blocks.
