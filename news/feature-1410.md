`update_metric()`, `metrics_labels()`: Faster metric updates with many labels.

The labels of a dynamic metric are hashed and compared as one block, and a `metrics_labels()` object keeps that block
until it changes, so repeated updates with the same labels look up the counter with a single `memcmp()`.
Reading a `metrics_labels()` object, `update_metric()` included, now keeps only the last value of each name and lists
the labels sorted by name; a null or empty value drops the name, as with a dict.
A `metrics_labels()` object holds at most 64 distinct labels; setting more fails.
