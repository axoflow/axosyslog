`disk-buffer()`: Fixed leaving an empty disk-buffer file behind if the old one could not be opened

If a disk-buffer file could not be opened at startup, two new ones were created instead, but only the second one
was used.
