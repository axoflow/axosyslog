`update_metric()`, `metrics_labels()`: Faster metric updates with many labels.

The labels of a dynamic metric are hashed and compared as one block, and a `metrics_labels()` object keeps that block
until it changes, so repeated updates with the same labels look up the counter with a single `memcmp()`. Setting a
label to null or an empty string now drops the earlier values of that name in `dedup_metrics_labels()`, as a dict does.
