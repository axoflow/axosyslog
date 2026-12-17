`filterx`: fix `dedup_metrics_labels()` losing labels and a crash in `+=`

`dedup_metrics_labels()` could drop some labels and duplicate others when the labels had more than one name.
A failing `+=` on a variable, e.g. adding a string to an integer, crashed AxoSyslog instead of reporting an error.
