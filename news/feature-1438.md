`filterx`: Faster `+=` of a literal dict to a dict or a `metrics_labels()` object.

`mapping += {...}` now sets the elements of the literal on the left hand side directly, without building a dict from
it first.
