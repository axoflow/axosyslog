`file()`, `pipe()` destinations: Fixed a crash at shutdown or reload when messages could not be written,
for example on a full disk. Fixed the loss of the unwritten messages of a `disk-buffer()` at a restart.
