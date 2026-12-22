`filterx`: named FilterX bodies can be referenced from log paths

A body defined as `filterx "name" { ... };` can now be used directly in a log path as `filterx("name");`, in addition to
calling it as `name()` from another FilterX block. It works as if the body was written there as a `filterx {}` block.
