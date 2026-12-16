`kafka()` source: fix sources sharing the bookmark of a partition

With `persist-store("local")`, every `kafka()` source reading the same partition shared one bookmark, so a new source
started at another source's offset, and sources reading the same topic overwrote each other's position. Bookmarks
are now kept per source; existing ones are taken over on the first start after the upgrade.
