4.31.0
======

AxoSyslog is binary-compatible with syslog-ng [1] and serves as a drop-in replacement.

We provide [cloud-ready container images](https://github.com/axoflow/axosyslog/#container-images) and Helm charts.

Packages are available in our [APT](https://github.com/axoflow/axosyslog/#deb-packages) and [RPM](https://github.com/axoflow/axosyslog/#rpm-packages) repositories (Ubuntu, Debian, AlmaLinux, Fedora).

Check out the [AxoSyslog documentation](https://axoflow.com/docs/axosyslog-core/) for all the details.

## Highlights

  * `kafka()`: Added a new source that consumes messages from Apache Kafka.

    A single source can read any number of topics. For each topic, you can list the partitions to read, or ask for
    all of them with `-1`. A topic name starting with `^` is a regular expression that matches several topics at once.

    `workers()` scales the processing: one thread fetches the messages from the brokers and the others process them
    in parallel. After a restart, the source continues where it left off.

    ```
    source s_kafka {
      kafka(
        bootstrap-servers("broker-1:9092,broker-2:9092")
        topic(
          "orders" => "0,1"
          "payments" => "-1"
          "^app-.*" => "-1"
        )
        workers(8)
      );
    };
    ```
    ([#1301](https://github.com/axoflow/axosyslog/pull/1301))


## Features

  * `opentelemetry()`, `axosyslog-otlp()`, `clickhouse()`, `loki()`, `bigquery()`, `google-pubsub-grpc()`, `arrow-flight()`
    destinations: Added the `idle-reconnect-timeout()` option.

    When a worker's connection has carried no request for longer than the given number of seconds, the worker opens a
    fresh connection before it sends the next batch, instead of writing into a flow that a load balancer, NAT or
    firewall may have silently forgotten. The default is 0, which disables it.
    ([#1318](https://github.com/axoflow/axosyslog/pull/1318))


## Bugfixes

  * Security: Fixed memory safety issues in the `axosyslog-otlp()` and `snmp()` destinations and in the
    `group-lines()` and `grouping-by()` parsers.
    ([#1401](https://github.com/axoflow/axosyslog/pull/1401))

  * Security: Fixed memory safety issues in `rename()`, the `opentelemetry()` destination, boolean type casting
    and partition key evaluation.
    ([#1409](https://github.com/axoflow/axosyslog/pull/1409))

  * `cfg-args`: Preserve explicit empty strings when forwarding SCL block arguments.

    Nested blocks now receive the empty string when it is forwarded through `__VARARGS__`.
    ([#1391](https://github.com/axoflow/axosyslog/pull/1391))

  * `log`: Fixed `flags(destination-failover)` with an `if (filter) {} else {}`: when the destination in the `if` branch
    was unreachable, a `flags(fallback)` log statement got a copy of the message too, and when that destination filtered
    the message out, the message was lost instead of failing over.

    A destination that delivers nowhere (e.g. an empty `destination {}`) no longer counts as a delivery, so an unreachable
    destination after it fails over as expected. An unreachable destination no longer triggers a `flags(fallback)` branch
    inside a failover alternative, the next alternative gets the message instead.
    ([#1395](https://github.com/axoflow/axosyslog/pull/1395))

  * `template`: Fixed multi-digit `${name}@N` references pointing at the wrong message of the correlation context

    For example, `${MSG}@12` referred to the 14th message instead of the 13th. Indices too large to be valid now
    expand to an empty string, like other out of range references.
    ([#1405](https://github.com/axoflow/axosyslog/pull/1405))

  * FilterX: Fixed an assertion failure when a configuration with a partially constant nested list or dict literal,
    for example `[[2], $x]`, was freed at shutdown. Only debug builds (`--enable-debug`) were affected.
    ([#1402](https://github.com/axoflow/axosyslog/pull/1402))



[1] syslog-ng is a trademark of One Identity.

## Discord

For a bit more interactive discussion, join our Discord server:

[![Axoflow Discord Server](https://discordapp.com/api/guilds/1082023686028148877/widget.png?style=banner2)](https://discord.gg/E65kP9aZGm)

## Credits

AxoSyslog is developed as a community project, and as such it relies
on volunteers, to do the work necessary to produce AxoSyslog.

Reporting bugs, testing changes, writing code or simply providing
feedback is an important contribution, so please if you are a user
of AxoSyslog, contribute.

We would like to thank the following people for their contribution:

Andras Mitzki, Attila Szakacs-Bertok, Balazs Scheidler, Balint Ferencz, Hofi,
László Várady, Ray Wong, Szilard Parrag, Tamás Kosztyu
