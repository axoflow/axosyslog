`disk-buffer()`: Lowered the CPU cost of reading reliable disk buffers in destinations that start a new batch whenever
the value of `worker-partition-key()` changes, by reading each message only once.
