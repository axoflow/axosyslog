`filterx`: Lowered the cost of copying a dict, for example on the first write to a copy of a variable: the copy now
takes a single allocation and copies only the entries in use.
