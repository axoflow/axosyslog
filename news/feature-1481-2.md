`dqtool`: Added the `recover` command

`dqtool recover <file>` drops the damaged part of a disk-buffer file that was not stopped cleanly, just like syslog-ng
does at startup. It changes the file, so it asks for confirmation, unless `--yes` is used.
