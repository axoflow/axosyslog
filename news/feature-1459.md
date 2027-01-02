`filterx`: Lowered the CPU cost of assignments to variables: an assignment no longer searches the parent scopes
when no `declare` statement names the variable, and no longer copies the old value it overwrites.
