`metrics-probe()`, `update_metric()`: fix a crash when a label value contains a NUL byte

Label values are not cut at the first NUL byte anymore, it is shown as `\\x00` in the prometheus output.
