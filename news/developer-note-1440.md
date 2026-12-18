`stats`: unregister counters by the counter item

`stats_unregister_counter_item()` unregisters a counter without its key. `StatsCluster` now stores its counters inline,
so it is variable size: modules built against the public headers need a rebuild.
