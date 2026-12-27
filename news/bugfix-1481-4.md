`disk-buffer()`: Disk-buffer files are now locked, so two processes cannot write the same file

If a file is locked by another process for more than 5 seconds at startup, a new one is started and the old one is left
untouched. `dqtool truncate` and `dqtool relocate` refuse files that are in use, and `dqtool` returns a non-zero exit
code on errors.
