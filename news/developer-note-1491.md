`stats`: do not save the keys of the counters

The keys are now freed right after the counters are registered. `LogQueue`, `LogSource`, `LogDriver`, `LogScheduler` and
`LogThreadedDestDriver` changed: modules built against the public headers need a rebuild.
