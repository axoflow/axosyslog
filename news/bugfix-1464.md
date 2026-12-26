`filterx`: Fixed stale errors in `failure_info()`: errors suppressed by expressions like `isset()`, `switch` or
`set_fields()` could be listed for a later, unrelated failure of the same block, and many of these could hide the real
error. With JIT, a suppressed error in the arguments of a function could also make the real error disappear.
