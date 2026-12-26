`filterx`: fix `+=` running out of memory when a list or `metrics_labels()` is added to itself

For example: `my_list += my_list;`
