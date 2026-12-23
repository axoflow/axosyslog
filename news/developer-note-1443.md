`stats`: `stats_unregister_counter()` takes only the counter

The key based `stats_unregister_counter()` and `stats_unregister_dynamic_counter()` are removed. Unregister a counter
with `stats_unregister_counter(&counter)`, which finds the cluster from the counter itself.
