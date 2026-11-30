4.30.0
======

AxoSyslog is binary-compatible with syslog-ng [1] and serves as a drop-in replacement.

We provide [cloud-ready container images](https://github.com/axoflow/axosyslog/#container-images) and Helm charts.

Packages are available in our [APT](https://github.com/axoflow/axosyslog/#deb-packages) and [RPM](https://github.com/axoflow/axosyslog/#rpm-packages) repositories (Ubuntu, Debian, AlmaLinux, Fedora).

Check out the [AxoSyslog documentation](https://axoflow.com/docs/axosyslog-core/) for all the details.

## Highlights

### Splunk S2S transport

The new `transport("splunk-s2s")` of the `network()` source and destination speaks Splunk-to-Splunk (S2S), the
protocol of the Splunk forwarders and indexers. A destination sends events directly to an indexer, a source
receives them from a universal forwarder.

Name-value pairs:
  * `${.splunk.index}`: the index of the event, the destination defaults to `main`
  * `${.splunk.source}` and `${.splunk.sourcetype}`: the destination defaults to `axosyslog`
  * `${.splunk.host}`: the destination defaults to `$HOST`

The destination sets these fields of each event from the name-value pairs of the message, and the source stores
the received values in the same pairs. The destination requests indexer acknowledgements, so a message is
acknowledged only when the indexer confirmed it. The source sends acknowledgements when the forwarder requests
them. Compressed streams are not supported, such a connection is closed with an error. Events larger than
`log-msg-size()` are dropped or trimmed.

The transport is in the `axosyslog-mod-splunk-s2s` DEB and the `axosyslog-splunk-s2s` RPM package.

Example configuration:

```
destination d_splunk {
  network("indexer.example.com" port(9997) transport("splunk-s2s") template("$MSG"));
};

source s_s2s {
  network(port(9997) transport("splunk-s2s") flags(no-parse));
};
```
([#1251](https://github.com/axoflow/axosyslog/pull/1251))

### Lumberjack (Beats) source

The new `transport(lumberjack())` of the `network()` source receives events over the Lumberjack protocol, which
Filebeat, the other Beats and Logstash speak. Both protocol versions (v1 and v2) are accepted, and so are
compressed frames. Every event lands in `$MESSAGE` as the JSON the sender wrote, untouched by the syslog parser,
and `${.lumberjack.version}` names the protocol version it arrived in, so a `json-parser()` or FilterX picks the
fields up from there.

Options of `lumberjack()`:
  * `max-window-size()`: the largest window accepted, `0` for unlimited, defaults to `10000`, align it with the
    batch size of the sender
  * `keepalive-interval()`: seconds between keepalives while a window waits for its acknowledgement, `0` disables
    it, defaults to `5`
  * `window-timeout()`: seconds a window may stall mid-way before the connection is closed, `0` disables it,
    defaults to `30`
  * `max-inflated-size()`: the most bytes a single compressed frame may inflate to, `0` for unlimited, defaults to
    `67108864`
  * the options of the `network()` source: `tls()` runs TLS from the first octet as the protocol has it,
    `log-msg-size()` bounds a single event, `idle-timeout()` bounds the wait for the next window

Example configuration:

```
source s_beats {
  network(
    port(5044)
    transport(lumberjack(max-window-size(2048)))
    tls(
      key-file("/etc/syslog-ng/beats.key")
      cert-file("/etc/syslog-ng/beats.crt")
      peer-verify(optional-untrusted)
    )
  );
};

log { source(s_beats); destination(d_buffered); flags(flow-control); };
```
([#1268](https://github.com/axoflow/axosyslog/pull/1268))

### Destination failover

The new experimental `flags(destination-failover)` log statement flag routes messages over an ordered set of
destination paths: when a destination is unreachable, messages go to the next path, and they return to the first
one as soon as it becomes available again. The last path never rejects messages, so when every destination is
unreachable, it buffers them as it would without the flag.

The flag goes on the enclosing `log {}` statement and applies to everything nested in it. The alternatives inside
it need `flags(final)`, or use `if {} else {}`, which implies it.

Example configuration:

```
log {
    log { destination(primary); flags(final); };
    log { destination(secondary); flags(final); };
    flags(destination-failover);
};
```

```
log {
    if {
        destination(primary);
    } else {
        destination(secondary);
    };
    flags(destination-failover);
};
```

Network (`network()`, `tcp()`, `udp()`, ...), threaded (e.g. `http()`, `python()`) and `file()` destinations report
themselves unreachable while they cannot connect or cannot open their file. A threaded destination stays
unreachable until it delivers a batch again, or has nothing left to retry after a dropped one. A destination
reference is handled as a unit, so a message dropped inside it (e.g. by `filterx`) also triggers the failover.
([#1218](https://github.com/axoflow/axosyslog/pull/1218),
[#1377](https://github.com/axoflow/axosyslog/pull/1377),
[#1383](https://github.com/axoflow/axosyslog/pull/1383))

## Features

  * `tls()`: Added the opt-in `ssl-options(partial-chain)` value, for sources and destinations.

    With it, a certificate in `ca-file()` or `ca-dir()` is a trust anchor even if it is not a self-signed root, for
    example an intermediate CA. Verification then stops at that certificate, so the validity, CRL and name
    constraints of the certificates above it are not checked.

    ```
    destination {
      network("logs.example" transport("tls") tls(ca-file("intermediate.crt") ssl-options(partial-chain)));
    };
    ```
    ([#1376](https://github.com/axoflow/axosyslog/pull/1376))

  * `network()`, `syslog()`, `tcp()` destinations: Added the `server-name()` TLS option.

    The server certificate is verified against this name instead of the address the destination connects to (also for
    failover servers), so a destination can connect to an IP address or a load balancer and still verify the name of the
    server. With `sni(yes)`, the name is also sent as SNI; an empty value means the option is not set.

    ```
    destination { network("10.0.0.5" transport("tls") tls(ca-file("ca.crt") server-name("logs.example.com"))); };
    ```
    ([#1376](https://github.com/axoflow/axosyslog/pull/1376))

  * `syslog-ng-ctl reload`: Added the reporting of the configuration errors that cause the reload to fail, both
    syntax and initialization errors.

    ```
    $ syslog-ng-ctl reload
    Config reload failed, reverted to previous config

    Error binding socket; addr='AF_INET(99.99.99.99:514)', error='Cannot assign requested address (99)'
    Error initializing message pipeline; plugin_name='tcp', location='etc/syslog-ng-diskq.conf:8:11'
    Error initializing new configuration, reverting to old config;
    ```
    ([#1326](https://github.com/axoflow/axosyslog/pull/1326))

  * `stats`: Added the `tag-stats(yes|no|auto)` option to the `stats()` block to control the per-tag counters, like
    `syslog-stats()`.

    `auto` keeps registering them at `stats(level(3))`, `yes` registers them regardless of the level and `no` turns
    them off.
    ([#1351](https://github.com/axoflow/axosyslog/pull/1351))

  * `filterx-tool`: Added an experimental command line tool for working with FilterX code interactively.

    Currently, only the `script` subcommand is implemented:
    `filterx-tool script --syntax-only <file>` parses a file as FilterX code and reports whether it is valid
    `filterx-tool script --print-ast <file>` prints the abstract syntax tree of the parsed code as JSON
    ([#1191](https://github.com/axoflow/axosyslog/pull/1191))

  * `format_sdata()` FilterX function: Added a new function, which formats a dict of the form
    `{"SD-ID": {"PARAM": value}}` as RFC5424 structured data, escaped the same way as the `$SDATA` macro.

    `format_syslog_5424()` got a new `sdata` argument. A string is used as the structured data verbatim, a dict is
    formatted the way `format_sdata()` does it.

    `format_syslog_5424()` no longer renders the message's own structured data on its own. Pass `sdata=$SDATA` to
    keep it.
    ([#1297](https://github.com/axoflow/axosyslog/pull/1297))

  * `geoip()` FilterX function: Added a new function, which performs a MaxMind GeoIP2/GeoLite2 database lookup for
    an IP address, like the `$(geoip2)` template function.

    It returns typed FilterX values, and a dict or a list when `field` points to a map or an array (`field=""`
    returns the whole record).

    ```
    $country = geoip($HOST_FROM);
    $city = geoip($HOST_FROM, kind="city", field="city.names.en");
    $location = geoip($HOST_FROM, kind="city", field="location");
    $asn = geoip($HOST_FROM, kind="asn", field="autonomous_system_organization");
    $custom = geoip($HOST_FROM, database="/opt/geoip/custom.mmdb", field="");
    ```

    `kind` selects the database by its type (`country`, `city` or `asn`) instead of its file name, the
    `geoip-databases.tsv` file maps the kinds to database files. The `$(geoip2)` template function and the
    `geoip2()` parser also accept the kind.
    ([#1361](https://github.com/axoflow/axosyslog/pull/1361))

  * `filterx`: Added the `random()` and `random_bool()` functions.

    `random()` returns a double in `[0, 1)`, `random(n)` an integer in `[0, n)`, and `random_bool(p)` returns `true`
    with probability `p` (`0.5` by default). For example, `if (not random_bool(0.01)) { drop; };` keeps about 1% of
    the messages. The values are not cryptographically secure.
    ([#1309](https://github.com/axoflow/axosyslog/pull/1309))

  * `$(bucket)`: Added a new template function.

    `$(bucket <bucket-count> value...)` hashes its value arguments and returns a deterministic bucket index in
    `[0, bucket-count)`, so a filter can route messages down one of several log paths based on message content, for
    example by `$HOST`. The `--weights W1,W2,...` option replaces the bucket count to give buckets unequal shares.
    ([#1266](https://github.com/axoflow/axosyslog/pull/1266))

  * `$(format-json)` and the other `value-pairs()` based template functions: Added the `key => value` syntax as an
    alternative to `key=value`.

    ```
    $(format-json "host" => "${HOST}" "msg" => "${MSG}")
    ```
    ([#1306](https://github.com/axoflow/axosyslog/pull/1306))

  * `opentelemetry()` destination: Added a `prefix()` option, which tells the driver where to read the outgoing OTLP
    payload from, replacing the default `.otel_raw` name-value prefix.

    This lets a configuration hand the destination a record it assembled itself, for example with
    `${.axo.log} = otel_logrecord(...)` and `prefix(".axo")`.
    ([#1339](https://github.com/axoflow/axosyslog/pull/1339))

  * `opentelemetry()` source: Added support for reloading the TLS key and certificates.

    A configuration reload now picks up the renewed files without restarting the gRPC server, so the client
    connections stay open. It needs a gRPC version that has `InMemoryCertificateProvider`, the container image ships
    one.
    ([#1384](https://github.com/axoflow/axosyslog/pull/1384))

  * `arrow-flight()`: Added the `response-action()` option, which sets how AxoSyslog reacts to the Arrow Flight
    result of a batch.

    The keys are Arrow status codes, not gRPC ones: `io-error`, `cancelled` and `unknown-error` (`disconnect` by
    default), `invalid`, `key-error`, `already-exists` and `not-implemented` (`drop` by default). The actions are
    `disconnect`, `retry`, `drop` and `success`.

    ```
    arrow-flight(
      url("grpc://localhost:8815")
      path("logs")
      schema("message" STRING => $MSG)
      response-action(
        invalid => disconnect
        io-error => drop
      )
    );
    ```
    ([#1340](https://github.com/axoflow/axosyslog/pull/1340))

  * `kafka()`: Added the `kafka-logging()` option to control what happens with librdkafka's own log messages.

    `kafka` (the default) forwards them into syslog-ng's log: errors and warnings are always logged, notice and info
    need `-v`, and debug needs `-d`. `disabled` turns librdkafka's logging off, `trace` logs every line at trace level.
    ([#1305](https://github.com/axoflow/axosyslog/pull/1305))

  * `cloud-auth()`: Added client certificate authentication to `azure(monitor())`.

    `cert-file()` and `key-file()` set the certificate and the private key of the application, in place of
    `app-secret()`. `ca-file()` and `ca-dir()` set the CA certificates that verify the token endpoint. The access
    token is now requested again when the destination receives a `401` response.
    ([#1296](https://github.com/axoflow/axosyslog/pull/1296))


## Bugfixes

  * `@define`, `@include`: Fixed `include-path` and the other path globals being reset to their defaults.

    A template using `$(if)` or `$(grep)` restored the default `include-path`, so every later `@include` glob silently
    matched nothing. `scl.conf` contains such a template, so the includes placed after it were lost.
    ([#1333](https://github.com/axoflow/axosyslog/pull/1333))

  * `config`, `template`: Fixed a crash and out-of-bounds reads on syntax errors.

    A number with a `k`, `M` or `G` suffix that does not fit in a 64-bit integer is now a syntax error instead of
    silently overflowing.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `syslog-ng --list-paths`: Fixed an error on a missing `in-list()` file, and on a missing `key-file()`,
    `cert-file()` or `ca-file()` in the `tls()` of `opentelemetry()` and the other gRPC based drivers.

    These files are read while the config is parsed, so `--list-paths` failed instead of listing them.
    ([#1310](https://github.com/axoflow/axosyslog/pull/1310))

  * `parallelize()`: Fixed a crash with `file()`, `program()`, `kafka()`, `opentelemetry()` and the HTTP based sources.

    AxoSyslog crashed as soon as the first message arrived when one of these sources was followed by
    `parallelize()` with `workers()` set to 1 or more.
    ([#1362](https://github.com/axoflow/axosyslog/pull/1362))

  * `syslog-ng-ctl stats prometheus`: Fixed histogram buckets not being cumulative.

    Note: If your dashboards or alerts worked around the old values, remove the workaround after upgrading.
    ([#1350](https://github.com/axoflow/axosyslog/pull/1350))

  * `syslogng_events_allocated_bytes`: Fixed the gauge wrapping below zero when messages are read back from a
    disk buffer.
    ([#1322](https://github.com/axoflow/axosyslog/pull/1322))

  * `filterx`: Fixed memory leaks and use-after-free errors, most of them on reload or shutdown.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))
    ([#1385](https://github.com/axoflow/axosyslog/pull/1385))
    ([#1386](https://github.com/axoflow/axosyslog/pull/1386))

  * `filterx`: Fixed `set_timestamp()` and `set_pri()` leaking their change into sibling log paths and branches
    when the message was shared between them.
    ([#1314](https://github.com/axoflow/axosyslog/pull/1314))

  * `filterx`: Fixed crashes, out-of-bounds memory accesses and an infinite loop on malformed input and invalid
    expressions.

    The fixes are in `parse_json()`, `parse_kv()`, `parse_cef()`, `parse_leef()`, the `=~`, `!~` and `in` operators,
    in-place integer addition, number formatting and function calls without arguments.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed the string form of a double in scientific notation whose exponent ends in zero,
    such as 2.5e20: the trailing zeroes of the exponent were cut, silently changing the magnitude.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed `break` not leaving the innermost enclosing `switch` from a nested block inside a case.

    A `break` outside of a `switch` is now a configuration error ("break statement not within a switch"), it used to
    leave the innermost block.
    ([#1327](https://github.com/axoflow/axosyslog/pull/1327))

  * `filterx`: The `in` operator now evaluates to `false` when the right-hand side is an empty dict,
    instead of failing with an unexplained error.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `strptime()` FilterX function, `date-parser()`: Fixed out-of-bounds reads and undefined behavior on malformed
    input and format strings.

    An out-of-range day of year now rolls over into the previous or the following year.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `template`: Fixed a memory leak when a template contained an empty template function call, `$()`.
    ([#1386](https://github.com/axoflow/axosyslog/pull/1386))

  * `geoip2()` parser, `$(geoip2)`: Fixed memory leaks of the GeoIP database on configuration reloads.
    ([#1361](https://github.com/axoflow/axosyslog/pull/1361))

  * `match()`: Fixed matching against an empty `template("")`.
    ([#1375](https://github.com/axoflow/axosyslog/pull/1375))

  * `disk-buffer()`: Fixed `dqtool info` and the "Reliable disk-buffer state" log line not counting the backlog
    records of a reliable disk-buffer file in `number_of_messages`.

    These records were handed to the destination but not acked yet, so they are still in the file and are delivered
    again after a restart.
    ([#1298](https://github.com/axoflow/axosyslog/pull/1298))

  * `disk-buffer()`: Fixed losing messages from disk-buffer files written by syslog-ng or by AxoSyslog 4.11 and older.

    A message that filled its name-value table exactly could not be read back, and in the memory part of a
    non-reliable disk-buffer every message after it was lost too.
    ([#1324](https://github.com/axoflow/axosyslog/pull/1324))

  * `file()`: Fixed `fsync(yes)` not syncing the file after a partially written
    batch.
    ([#1335](https://github.com/axoflow/axosyslog/pull/1335))

  * `stdin()`, `stdout()`: Fixed the `owner()`, `group()` and `perm()` global options being applied to the standard
    input and output.
    ([#1390](https://github.com/axoflow/axosyslog/pull/1390))

  * `opentelemetry()` source: Fixed a crash at stop or after a reload.

    AxoSyslog crashed at stop, or after a reload that changed or removed an `opentelemetry()` source, when the source
    still had messages queued on a flow-controlled log path.
    ([#1343](https://github.com/axoflow/axosyslog/pull/1343))

  * `opentelemetry()` source: Fixed the loss of `schema_url` in `mode(filterx-dict)`.

    The resource and scope `schema_url` are now available as the `resource_schema_url` and `scope_schema_url` string
    variables, next to `resource`, `scope` and `log`. They are set even if empty.
    ([#1363](https://github.com/axoflow/axosyslog/pull/1363))

  * `arrow-flight()`, `opentelemetry()`: Fixed an abort at startup when the Apache Arrow library bundles the
    OpenTelemetry protobuf descriptors, as the Apache Arrow 26.0.0 packages do.
    ([#1308](https://github.com/axoflow/axosyslog/pull/1308))

  * `elasticsearch-bulk()`, `ehttp()`: Fixed the `$TRANSPORT` macro, which was left unset instead of `http`.
    ([#1359](https://github.com/axoflow/axosyslog/pull/1359))

  * `kafka()` destination: Fixed the `syslogng_output_event_bytes_total` metric not being updated.
    ([#1303](https://github.com/axoflow/axosyslog/pull/1303))

  * `graylog2()`, `$(format-gelf)`: Fixed sending only a NUL byte for messages with a non-numeric PID.

    `_pid` is now only sent when the PID is plain decimal digits, otherwise it is left out and the message is sent.
    ([#1295](https://github.com/axoflow/axosyslog/pull/1295))

  * `graylog2()`, `$(format-gelf)`: Fixed sending only a NUL byte when `frac-digits()` is set.

    The timestamp is now emitted as a JSON number as-is, keeping sub-second precision as GELF allows.
    ([#1294](https://github.com/axoflow/axosyslog/pull/1294))

  * `ebpf()`: Fixed a compilation failure of the eBPF program when the kernel of the build host declares
    `bpf_stream_vprintk()` differently than the installed libbpf headers (for example libbpf 1.7.0 on a recent kernel).
    ([#1374](https://github.com/axoflow/axosyslog/pull/1374))


## Notes to developers

  * `build`: Consolidated how the C++ linker is picked, one way for a libtool library, one for a program.

    Every library whose C++ comes from a convenience library or from a static LLVM sets `--tag=CXX` in its per-target
    `LIBTOOLFLAGS`; the `nodist_EXTRA` fake C++ source is gone from the libraries. `CCLD` is the C++ driver only in
    monolithic builds, where the C++ objects end up inside the programs; in a dynamic build the modules carry their own
    libstdc++ dependency and the syslog-ng binary no longer depends on it itself.
    ([#1285](https://github.com/axoflow/axosyslog/pull/1285))


## Other changes

  * `memory`: Non-cloned messages are now freed in the thread that allocated them, which improves throughput with
    several input threads.

    The `syslogng_events_allocated_bytes` gauge (`msg_allocated_bytes`) is now only registered at `stats(level(3))`,
    as updating it from every thread was a bottleneck.
    ([#1332](https://github.com/axoflow/axosyslog/pull/1332))

  * `memory`: Cloned messages are now also freed in the thread that allocated them, which improves throughput when log
    paths fork and modify messages in their branches.
    ([#1388](https://github.com/axoflow/axosyslog/pull/1388))

  * Memory queues: Improved message latency and performance of memory queues with a `log-fetch-limit()` value larger
    than 1024.
    ([#1365](https://github.com/axoflow/axosyslog/pull/1365))

  * Memory queues: Lowered the CPU cost of acknowledging messages in the destination
    thread by batching ACKs.
    ([#1334](https://github.com/axoflow/axosyslog/pull/1334))

  * Memory queues: Improved the throughput with several input threads by keeping the state of the source, queue and
    writer threads on separate CPU cache lines.
    ([#1331](https://github.com/axoflow/axosyslog/pull/1331))

  * `sources`: Lowered the per-message overhead of `$HOST_FROM` resolution.

    The resolved peer hostname is now reused within the same second, and resolving it no longer forces an extra
    clock read for every message.
    ([#1348](https://github.com/axoflow/axosyslog/pull/1348))

  * `network()`, `syslog()`, `file()`, `pipe()`, `program()`, `stdout()`: Lowered the CPU usage of destinations that
    write formatted lines, by reusing their buffers and writing up to `flush-lines()` messages with a single write.

    `pipe()`, `program()` and `stdout()` now batch their writes like `file()` does, instead of writing each message
    separately.
    ([#1335](https://github.com/axoflow/axosyslog/pull/1335))

  * `templates`, destinations: Lowered the CPU cost of formatting BSD and ISO timestamps by caching the formatted
    value in each thread.
    ([#1366](https://github.com/axoflow/axosyslog/pull/1366))

  * `syslog-ng-ctl`: Improved the performance of the `stats prometheus` and `stats csv` queries on busy hosts with many
    time series.
    ([#1371](https://github.com/axoflow/axosyslog/pull/1371))

  * `loggen`: Sends messages to stream sockets in 64 KiB batches and generates them more efficiently, using ~6% of the
    CPU it needed before.

    The generated messages are unchanged.
    ([#1337](https://github.com/axoflow/axosyslog/pull/1337))

  * `internal()`: Added a `severity` label to the `syslogng_internal_events_total` metric.

    One series per syslog severity (`err`, `warning`, `notice`, `info`, `debug`, ...) counts every message
    syslog-ng logs about itself, next to the existing `result` series. A rise in the `err` or `warning` series marks
    the minute syslog-ng started to log errors, also for failures that have no dedicated counter.
    ([#1321](https://github.com/axoflow/axosyslog/pull/1321))

  * `network()`, `syslog()`, `tcp()`, `unix-*()`, `http()` destinations: Added the
    `syslogng_output_connection_failures_total` metric.

    The counter has a `reason` label with the class of each lost or failed connection. Socket destinations report
    `refused`, `timeout`, `no-route`, `reset`, `eof`, `resolve` or `error` from the errno of the failing call, the
    `http()` destination reports `resolve`, `connect`, `timeout`, `reset`, `tls` or `error` from the curl error class.
    ([#1323](https://github.com/axoflow/axosyslog/pull/1323))

  * `arrow-flight()`: Added the `syslogng_output_grpc_requests_total` metric, counting every batch write by its
    `response_code`, like the gRPC-based destinations do.

    The response codes follow Arrow Flight's status codes (`ok`, `unavailable`, `unauthenticated`, ...).
    ([#1319](https://github.com/axoflow/axosyslog/pull/1319))

  * `syslog-ng-ctl show-license-info`: Changed the output to the AxoSyslog version, copyright and license notice.
    ([#1378](https://github.com/axoflow/axosyslog/pull/1378))

  * `contrib/selinux`: Revived the SELinux policy module.

    It is now named `axosyslog`, uses the AxoSyslog paths and service name, and covers RHEL 10.
    ([#1293](https://github.com/axoflow/axosyslog/pull/1293))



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

Adam Kiss, Adrian Robotka, Andras Mitzki, Antal Nemes, Attila Szakacs-
Bertok, Balazs Scheidler, Balint Ferencz, C3B2W23, Hofi,
László Várady, Mate Ory, Szilard Parrag, Tamás Kosztyu
