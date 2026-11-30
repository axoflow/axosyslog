4.30.1
======

AxoSyslog is binary-compatible with syslog-ng [1] and serves as a drop-in replacement.

We provide [cloud-ready container images](https://github.com/axoflow/axosyslog/#container-images) and Helm charts.

Packages are available in our [APT](https://github.com/axoflow/axosyslog/#deb-packages) and [RPM](https://github.com/axoflow/axosyslog/#rpm-packages) repositories (Ubuntu, Debian, AlmaLinux, Fedora).

Check out the [AxoSyslog documentation](https://axoflow.com/docs/axosyslog-core/) for all the details.

## Highlights

<Fill this block manually from the blocks below>

## Features

  * `tls()`: Added the opt-in `ssl-options(partial-chain)` value, for sources and destinations.

    With it, a certificate in `ca-file()` or `ca-dir()` is a trust anchor even if it is not a self-signed root, for
    example an intermediate CA. Verification then stops at that certificate, so the validity, CRL and name constraints of
    the certificates above it are not checked.

    ```
    destination { network("logs.example" transport("tls") tls(ca-file("intermediate.crt") ssl-options(partial-chain))); };
    ```
    ([#1376](https://github.com/axoflow/axosyslog/pull/1376))

  * `syslog-ng-ctl reload`: report configuration errors that cause the reload to
    fail, both syntax and initialization errors are reported.

    Example syntax error:

    ```
    $ syslog-ng-ctl  reload
    Syntax error parsing configuration file, previous config remained intact

    Error parsing log statement: syntax error, unexpected LL_IDENTIFIER, expecting '}'

    In /etc/syslog-ng.conf:9:2-9:6:
    4
    5       log {
    6
    7       	source { stdin(); };
    8       	destination { network("0" port(1234) disk-buffer(capacity-bytes(1MiB))); };
    9-----> 	well
    9-----> 	^^^^
    10      };

    
    ```

    Example initialization error:
    ```
    $ syslog-ng-ctl  reload
    Config reload failed, reverted to previous config

    Error binding socket; addr='AF_INET(99.99.99.99:514)', error='Cannot assign requested address (99)'
    Error initializing message pipeline; plugin_name='tcp', location='etc/syslog-ng-diskq.conf:8:11'
    Error initializing new configuration, reverting to old config;
    ```
    ([#1326](https://github.com/axoflow/axosyslog/pull/1326))

  * `filterx-tool`: added an experimental command line tool for working with FilterX code interactively

    Currently, only the `script` subcommand is implemented:
    `filterx-tool script --syntax-only <file>` parses a file as FilterX code and reports whether it is valid
    `filterx-tool script --print-ast <file>` prints the abstract syntax tree of the parsed code as JSON
    ([#1191](https://github.com/axoflow/axosyslog/pull/1191))

  * `log`: Added the experimental `flags(destination-failover)` log statement flag.

    It routes messages over an ordered set of destination paths: when a destination is unreachable, messages go to the
    next path, and they return to the first one as soon as it becomes available again. The last path never rejects
    messages, so when every destination is unreachable, it buffers them as it would without the flag. The flag goes on
    the enclosing `log {}` statement and applies to everything nested in it; the alternatives inside it need
    `flags(final)`, or use `if {} else {}`, which implies it:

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
    themselves unreachable while they cannot connect or cannot open their file. A destination reference is handled as a
    unit, so a message dropped inside it (e.g. by `filterx`) also triggers the failover.

    A message a destination rejects does not continue along the rest of its path, so for example a `filterx` block
    following the destination in the same `channel` (updating a metric, say) only sees messages that destination accepted.
    The drivers of the same `destination {}` block, and the destinations of parallel `log {}` branches, are considered
    equivalent: the message is delivered if any of them accepts it, and fails over only if all of them reject it. A branch
    without a destination (e.g. one that only runs `filterx`) does not count as a delivery. Once a destination accepted the
    message, the destinations chained after it on the same path (e.g. a second `destination {}` block tapping the output)
    buffer instead of rejecting, so the message is not duplicated in the next path. A filter dropping the message after a
    destination accepted it still makes the path fail over, just as it would without the flag with `flags(final)`.
    ([#1218](https://github.com/axoflow/axosyslog/pull/1218))

  * `stats`: Added the `tag-stats(yes|no|auto)` option to the `stats()` block to control the per-tag counters, like
    `syslog-stats()`. `auto` keeps registering them at `stats(level(3))`, `yes` registers them regardless of the level and
    `no` turns them off.
    ([#1331](https://github.com/axoflow/axosyslog/pull/1331))

  * FilterX: Added `format_sdata()`, which formats a dict of the form `{"SD-ID": {"PARAM": value}}` as RFC5424
    structured data, escaped the same way as the `$SDATA` macro.

    `format_syslog_5424()` got a new `sdata` argument. A string is used as the structured data verbatim, a dict is
    formatted the way `format_sdata()` does it.

    `format_syslog_5424()` no longer renders the message's own structured data on its own. Pass `sdata=$SDATA` to keep it.
    ([#1297](https://github.com/axoflow/axosyslog/pull/1297))

  * `arrow-flight()`: Added `response-action()` option

    With this option, it is possible to fine tune how AxoSyslog
    behaves in case of different Arrow Flight results.

    The keys are Arrow status codes, not gRPC ones: the Arrow Flight
    client maps the server's gRPC status onto an Arrow status, and
    several gRPC codes land on the same Arrow code.

    Supported Arrow results and their default action:
      * `io-error` (gRPC `UNAVAILABLE`, `INTERNAL`, `ABORTED`, `DATA_LOSS`,
        `DEADLINE_EXCEEDED`, `PERMISSION_DENIED`, `UNAUTHENTICATED`): disconnect
      * `cancelled` (gRPC `CANCELLED`): disconnect
      * `unknown-error` (gRPC `UNKNOWN` and any unlisted code): disconnect
      * `invalid` (gRPC `INVALID_ARGUMENT`, `RESOURCE_EXHAUSTED`,
        `FAILED_PRECONDITION`, `OUT_OF_RANGE`): drop
      * `key-error` (gRPC `NOT_FOUND`): drop
      * `already-exists` (gRPC `ALREADY_EXISTS`): drop
      * `not-implemented` (gRPC `UNIMPLEMENTED`): drop

    Supported actions:
      * `disconnect`: reconnects and retries indefinitely, after `time-reopen()`
      * `retry`: retries the batch up to `retries()` times, then drops it
      * `drop`
      * `success`

    Usage:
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

  * `memory queues`: Improved message latency and performance of memory queues
    with a log-fetch-limit() value larger than 1024.  The handover between
    source and destination threads is now triggered once the batch reaches 1024
    messages.  This change has two effets, 1) it reduces latency, and 2) it
    limits the amount of memory (and thus cache) used by a single batch. This
    means the batch fits completely in the cache, significantly improving
    performance of the destination thread.
    ([#1365](https://github.com/axoflow/axosyslog/pull/1365))

  * `geoip()` FilterX function: added, performing a MaxMind GeoIP2/GeoLite2
    database lookup for an IP address, mirroring the `$(geoip2)` template
    function. Unlike the template function, it returns typed FilterX values
    and, given a `field` pointing to a map or array entry (or `field=""` for
    the whole record), returns a nested dict/list instead of a single scalar.

    ```
    $country = geoip($HOST_FROM);
    $city = geoip($HOST_FROM, kind="city", field="city.names.en");
    $location = geoip($HOST_FROM, kind="city", field="location");
    $asn = geoip($HOST_FROM, kind="asn", field="autonomous_system_organization");
    $custom = geoip($HOST_FROM, database="/opt/geoip/custom.mmdb", field="");
    ```

    `kind` selects the database by its type (`country`, `city` or `asn`, `country` by default) instead of its file name,
    so the same configuration works wherever the databases are installed. The kinds are mapped to files by
    `geoip-databases.tsv`: the shipped copy (e.g. `/usr/share/syslog-ng/geoip-databases.tsv`) lists the usual GeoIP2,
    GeoLite2 and DB-IP Lite locations, the first readable file wins. To point a kind elsewhere or to add new kinds, copy it
    to the configuration directory (e.g. `/etc/syslog-ng/geoip-databases.tsv`), which takes precedence and is kept on
    upgrades. If none of the files of a kind are readable, a warning is logged and `geoip()` returns `null` until a database
    is installed and the configuration is reloaded. Alternatively, `database` takes the path of the database explicitly.

    `field` is a dot-separated path into the database record: map keys, or a numeric index for arrays (e.g.
    `subdivisions.0.iso_code`). Its default is `country.iso_code`. The available fields depend on the database, for
    example:

      * Country databases: `country.iso_code`, `country.names.en`, `continent.code`, `registered_country.iso_code`
      * City databases additionally: `city.names.en`, `subdivisions.0.iso_code`, `postal.code`, `location.latitude`,
        `location.longitude`, `location.time_zone`
      * ASN databases: `autonomous_system_number`, `autonomous_system_organization`

    Names are localized: `names.en` can also be `names.de`, `names.fr`, `names.ja`, etc. Use `mmdblookup` or
    `field=""` to see the full record of an IP address.

    An IP address missing from the database, or a field missing from its record, yields `null`; an invalid IP address
    is an error.

    The `$(geoip2)` template function and the `geoip2()` parser also accept the kind, as an alternative to their database
    option: `$(geoip2 --kind asn --field autonomous_system_number ${HOST})` and `geoip2("${HOST}" kind("city"))`. Without
    either, they still use their earlier default.
    ([#1361](https://github.com/axoflow/axosyslog/pull/1361))

  * `build`: `--with-llvm-linking=shared|static` selects how the filterx JIT links LLVM

    `static` links the component archives into libsyslog-ng instead of depending on the shared libLLVM; the default stays
    whatever `llvm-config` reports. An installation without the libLLVM dylib is detected and linked statically as well.
    ([#1285](https://github.com/axoflow/axosyslog/pull/1285))

  * `lumberjack-proto`: added the Lumberjack (Beats) protocol receiver, `transport(lumberjack())` on the `network()` source

    Lumberjack is the protocol Filebeat, the other Beats and Logstash speak.

    Both protocol versions (v1 and v2) are accepted, and so are compressed
    frames.  Every event lands in `$MESSAGE` as the JSON the sender wrote,
    untouched by the syslog parser, and `${.lumberjack.version}` names the
    protocol version it arrived in, so a `json-parser()` or filterx picks the
    fields up from there.

    Example:
        source s_beats {
          network(port(5044) transport(lumberjack(max-window-size(2048)))
                  tls(key-file("/etc/syslog-ng/beats.key") cert-file("/etc/syslog-ng/beats.crt")
                      peer-verify(optional-untrusted)));
        };
        log { source(s_beats); destination(d_buffered); flags(flow-control); };

    Options of `lumberjack()`:
      * max-window-size(10000): the largest window accepted, 0 for unlimited; align it with the sender's batch size
      * keepalive-interval(5): seconds between keepalives while a window waits for its acknowledgement, 0 disables
      * window-timeout(30): seconds a window may stall mid-way before the connection is closed, 0 disables
      * max-inflated-size(67108864): the most bytes a single compressed frame may inflate to, 0 for unlimited

    Normal options of the `network()` driver also apply: `tls()` runs TLS from the first octet as the protocol has it,
    `log-msg-size()` bounds a single event, `idle-timeout()` bounds the wait for the next window.
    ([#1268](https://github.com/axoflow/axosyslog/pull/1268))

  * `kafka()`: Added the `kafka-logging()` option to control what happens with librdkafka's own log messages.
    `kafka` (the default) forwards them into syslog-ng's log: errors and warnings are always logged, notice and info
    need `-v`, and debug needs `-d`. `disabled` turns librdkafka's logging off, `trace` logs every line at trace level.
    ([#1305](https://github.com/axoflow/axosyslog/pull/1305))

  * `internal()`: Added a `severity` label to the `syslogng_internal_events_total` metric.

    One series per syslog severity (`err`, `warning`, `notice`, `info`, `debug`, ...) counts every message
    syslog-ng logs about itself, next to the existing `result` series. A rise in the `err` or `warning` series marks
    the minute syslog-ng started to log errors, also for failures that have no dedicated counter.
    ([#1321](https://github.com/axoflow/axosyslog/pull/1321))

  * `network()`, `syslog()`, `tcp()`, `unix-*()`, `http()` destinations: Added the `syslogng_output_connection_failures_total` metric.

    The counter has a `reason` label with the class of each lost or failed connection. Socket destinations report
    `refused`, `timeout`, `no-route`, `reset`, `eof`, `resolve` or `error` from the errno of the failing call, the `http()`
    destination reports `resolve`, `connect`, `timeout`, `reset`, `tls` or `error` from the curl error class.

    Until now `syslogng_output_unreachable` flipped with no reason, and an `http()` request that failed before a response
    arrived was not counted at all.
    ([#1323](https://github.com/axoflow/axosyslog/pull/1323))

  * `filterx`: Added the `random()` and `random_bool()` functions.

    `random()` returns a double in `[0, 1)`, `random(n)` an integer in `[0, n)`, and `random_bool(p)` returns `true`
    with probability `p` (`0.5` by default). They use a fast per-thread generator and are meant for per-message
    decisions: sampling (`if (not random_bool(0.01)) { drop; };` keeps about 1% of the messages), spreading the load
    across destinations at random (`random(3)` picks one of three branches), or sending a share of the traffic to a
    test pipeline. The values are not cryptographically secure.
    ([#1309](https://github.com/axoflow/axosyslog/pull/1309))

  * `memory queues`: Lowered the CPU cost of acknowledging messages in the destination
    thread by batching ACKs.
    ([#1334](https://github.com/axoflow/axosyslog/pull/1334))

  * `arrow-flight`: Added the `syslogng_output_grpc_requests_total` metric, counting every batch write by its
    `response_code`, like the gRPC-based destinations do.

    The response codes follow Arrow Flight's status codes (`ok`, `unavailable`, `unauthenticated`, ...).
    ([#1319](https://github.com/axoflow/axosyslog/pull/1319))

  * `basicfuncs`: Added the `$(bucket)` template function.

    `$(bucket <bucket-count> value...)` hashes its value arguments and returns a
    deterministic bucket index in `[0, bucket-count)`, so a `filter { "$(bucket
    ...)" == N }` inside a `channel` can route messages down one of several log
    paths based on message content (e.g. sharding by `$HOST`). The `--weights
    W1,W2,...` option replaces the plain bucket count to give buckets unequal
    shares, including a weight of `0` to drain a bucket entirely. The bucket count,
    the number of weights and each weight are limited to 4096.
    ([#1266](https://github.com/axoflow/axosyslog/pull/1266))

  * `opentelemetry()` destination: added a `prefix()` option, which tells the driver where to read the outgoing OTLP
    payload from, replacing the default `.otel_raw` name-value prefix. This lets a configuration hand the destination a
    record it assembled itself, for example with `${.axo.log} = otel_logrecord(...)` and `prefix(".axo")`.

    A leading `.` is the convention for name-value pairs kept out of the default `value-pairs()` scope, but it is not
    required. A trailing dot is optional, so `prefix(".axo")` and `prefix(".axo.")` are equivalent.
    The driver reads `<prefix>.type` (`log`, `metric` or `span`) plus `<prefix>.log` / `<prefix>.metric` / `<prefix>.span`,
    `<prefix>.resource`, `<prefix>.scope` and the two `<prefix>.{resource,scope}_schema_url` pairs. The per-field
    `.otel.*` fallback namespace is not affected, and `axosyslog-otlp()` does not accept the option.
    ([#1339](https://github.com/axoflow/axosyslog/pull/1339))

  * `network()`, `syslog()`, `tcp()` destinations: Added the `server-name()` TLS option.

    The server certificate is verified against this name instead of the address the destination connects to (also for
    failover servers), so a destination can connect to an IP address or a load balancer and still verify the name of the
    server. With `sni(yes)`, the name is also sent as SNI; an empty value means the option is not set.

    ```
    destination { network("10.0.0.5" transport("tls") tls(ca-file("ca.crt") server-name("logs.example.com"))); };
    ```
    ([#1376](https://github.com/axoflow/axosyslog/pull/1376))


## Bugfixes

  * `template`: Fixed a memory leak when a template contained an empty template function call, `$()`.
    ([#1386](https://github.com/axoflow/axosyslog/pull/1386))

  * `file()`: Fixed `fsync(yes)` not syncing the file after a partially written
    batch.
    ([#1335](https://github.com/axoflow/axosyslog/pull/1335))

  * `filterx`: Fixed a memory leak when a reload failed on an error in a FilterX block.
    ([#1386](https://github.com/axoflow/axosyslog/pull/1386))

  * `disk-buffer`: `dqtool info` and the "Reliable disk-buffer state" log line now count the backlog records of a
    reliable disk-buffer file in `number_of_messages`. These records were handed to the destination but not acked
    yet, so they are still in the file and are delivered again after a restart.
    ([#1266](https://github.com/axoflow/axosyslog/pull/1266))

  * `@define`, `@include`: Fixed `include-path` and the other path globals being reset to their defaults.

    A template using `$(if)` or `$(grep)` restored the default `include-path`, so every later `@include` glob silently
    matched nothing. `scl.conf` contains such a template, so the includes placed after it were lost.
    ([#1333](https://github.com/axoflow/axosyslog/pull/1333))

  * `filterx`: Fixed `set_timestamp()` and `set_pri()` leaking their change into sibling log paths and branches
    when the message was shared between them.
    ([#1314](https://github.com/axoflow/axosyslog/pull/1314))

  * `syslog-ng-ctl stats prometheus`: Fixed histogram buckets not being cumulative.

    Note: If your dashboards or alerts worked around the old values, remove the workaround after upgrading.
    ([#1350](https://github.com/axoflow/axosyslog/pull/1350))

  * `filterx`: `parse_json()` now replaces every unpaired UTF-16 high surrogate escape with U+FFFD, including
    one that is followed by literal text or by another escape.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `ebpf()`: Fixed a compilation failure of the eBPF program when the kernel of the build host declares
    `bpf_stream_vprintk()` differently than the installed libbpf headers (for example libbpf 1.7.0 on a recent kernel).
    ([#1374](https://github.com/axoflow/axosyslog/pull/1374))

  * `flags(destination-failover)`: Fixed threaded destinations (e.g. `http()`) counting as reachable again `time-reopen()`
    after a failed send without any evidence, so new messages kept piling up for a dead node instead of failing over. A
    threaded destination now stays unreachable until it delivers a batch again, or has nothing left to retry after a
    dropped one.
    ([#1383](https://github.com/axoflow/axosyslog/pull/1383))

  * `filterx`: Fixed a use-after-free on reload or shutdown when a statement wrote into a list or dict literal, such as
    `[][] = x`.
    ([#1385](https://github.com/axoflow/axosyslog/pull/1385))

  * `geoip2`: fixed memory leaks of the GeoIP database on configuration reloads, in both the `$(geoip2)` template function
    and the `geoip2()` parser.
    ([#1361](https://github.com/axoflow/axosyslog/pull/1361))

  * `filterx`: Fixed a memory leak in `move()` when the source cannot be unset.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `match()`: Fixed matching against an empty `template("")`, which passed an uninitialized length to the matcher.
    ([#1375](https://github.com/axoflow/axosyslog/pull/1375))

  * `filterx`: Fixed a memory leak in `unset()` when an argument is not unsettable.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`, templates: Fixed undefined behavior when formatting the smallest 64-bit integer,
    -9223372036854775808.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `syslogng_events_allocated_bytes`: Fixed the gauge wrapping below zero when messages are read back from a disk buffer.

    Deserialization recomputed a message's byte tally without adding the difference to the gauge, and freeing the
    message subtracted the whole tally, so every message replayed from disk pushed the gauge down by the uncounted part.
    ([#1322](https://github.com/axoflow/axosyslog/pull/1322))

  * `config`: Fixed a crash when a syntax error in an in-memory configuration snippet, such as a `$(filter ...)`
    template argument or a patterndb action condition, made the parser read past the end of the snippet.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `date-parser()`, FilterX `strptime()`: Fixed an out-of-bounds read when deriving the month from an out-of-range
    day of year. Such a day of year now rolls over into the previous or the following year.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `template`: Fixed an out-of-bounds read when compiling a template function argument list that ends with a
    backslash, such as `$(echo \`.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed an out-of-bounds read when `parse_kv()` is called with a NUL `value_separator`.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `graylog2()`, `$(format-gelf)`: Fixed sending only a NUL byte for messages with a non-numeric PID.

    The `_pid` field was cast with `int()`, which fails on a PID such as `worker-3`, so the whole JSON
    object was dropped. `_pid` is now only sent when the PID is plain decimal digits; otherwise it is
    left out and the message is sent.
    ([#1295](https://github.com/axoflow/axosyslog/pull/1295))

  * `filterx`: Fixed a crash when constant-folding an `in` expression whose right-hand side is not a container,
    such as `1 in 2`.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed the string form of a double in scientific notation whose exponent ends in zero,
    such as 2.5e20: the trailing zeroes of the exponent were cut, silently changing the magnitude.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed a crash when a `=~` or `!~` match with an invalid regexp pattern is part of a larger
    expression, such as an assignment or a comparison operand.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed undefined behavior when calling a function without arguments, such as `uuid()`.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `graylog2()`, `$(format-gelf)`: Fixed sending only a NUL byte when `frac-digits()` is set.

    The GELF `timestamp` field was cast with `int64()`, which fails on a fractional `${R_UNIXTIME}`, so
    the whole JSON object was dropped and only the terminating NUL byte was sent to Graylog.
    The timestamp is now emitted as a JSON number as-is, keeping sub-second precision as GELF allows.
    ([#1294](https://github.com/axoflow/axosyslog/pull/1294))

  * `date-parser()`, FilterX `strptime()`: Fixed an out-of-bounds read when parsing the `%G` (ISO week year)
    conversion.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `parallelize()`: Fixed a crash with `file()`, `program()`, `kafka()`, `opentelemetry()` and the HTTP based sources.

    AxoSyslog crashed as soon as the first message arrived when one of these sources was followed by
    `parallelize()` with `workers()` set to 1 or more.
    ([#1362](https://github.com/axoflow/axosyslog/pull/1362))

  * `config`: A number with a `k`, `M` or `G` suffix that does not fit in a 64-bit integer is now rejected as
    a syntax error instead of silently overflowing.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed a crash when an in-place integer addition keeps the value in the small-integer cache,
    for example `n += 0`.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `--list-paths`: fixed an error on a missing `in-list()` file, and on a missing `key-file()`, `cert-file()` or `ca-file()`
    in the `tls()` of `opentelemetry()` and the other gRPC based drivers. These files are read while the config is parsed,
    so `--list-paths` failed instead of listing them.
    ([#1310](https://github.com/axoflow/axosyslog/pull/1310))

  * `disk-buffer`: Fixed losing messages from disk-buffer files written by syslog-ng or by AxoSyslog 4.11 and older.
    A message that filled its name-value table exactly could not be read back, and in the memory part of a
    non-reliable disk-buffer every message after it was lost too.
    ([#1324](https://github.com/axoflow/axosyslog/pull/1324))

  * `filterx`: Fixed a crash when the `!~` operator is used with an invalid regexp pattern.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: `break` now leaves the innermost enclosing `switch`, as in C, also from a nested block inside a case.
    A `break` outside of a `switch` is now a configuration error ("break statement not within a switch"); it used to
    leave the innermost block.
    ([#1327](https://github.com/axoflow/axosyslog/pull/1327))

  * `date-parser()`, FilterX `strptime()`: Fixed undefined behavior when a `%s` epoch in the input
    has more digits than fit in a 64-bit integer.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed a use-after-free on reload or shutdown when a constant-folded container literal, such as
    `[] + []`, was later used in a `+` expression.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed a buffer overflow when formatting a floating point number of large magnitude.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `date-parser()`, FilterX `strptime()`: Fixed an out-of-bounds read when the format did not fully match the input.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `opentelemetry()` source: Fixed a crash at stop or after a reload.

    AxoSyslog crashed at stop, or after a reload that changed or removed an `opentelemetry()` source, when the source
    still had messages queued on a flow-controlled log path.
    ([#1343](https://github.com/axoflow/axosyslog/pull/1343))

  * `filterx`: The `in` operator now evaluates to `false` when the right-hand side is an empty dict,
    instead of failing with an unexplained error.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed an out-of-bounds write in `parse_json()` when a JSON string contains an unpaired UTF-16
    surrogate escape.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `config`: Fixed an out-of-bounds read when printing the location of a syntax error that spans multiple lines
    and the error column points past the end of the line.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `elasticsearch-bulk()`, `ehttp()`: Fixed the `$TRANSPORT` macro, which was left unset instead of `http`.
    ([#1359](https://github.com/axoflow/axosyslog/pull/1359))

  * `filterx`: `parse_cef()` and `parse_leef()` now reject a NUL `value_separator` with a configuration error.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `filterx`: Fixed an infinite loop in `parse_json()` when the input ends with a backslash.
    ([#1311](https://github.com/axoflow/axosyslog/pull/1311))

  * `opentelemetry()` source: Fixed the loss of `schema_url` in `mode(filterx-dict)`. The resource and scope
    `schema_url` are now available as the `resource_schema_url` and `scope_schema_url` string variables, next to
    `resource`, `scope` and `log`. They are set even if empty.
    ([#1363](https://github.com/axoflow/axosyslog/pull/1363))


## Notes to developers

  * `build`: one way to pick the C++ linker for a libtool library, one for a program

    Every library whose C++ comes from a convenience library or from a static LLVM sets `--tag=CXX` in its per-target
    `LIBTOOLFLAGS`; the `nodist_EXTRA` fake C++ source is gone from the libraries. `CCLD` is the C++ driver only in
    monolithic builds, where the C++ objects end up inside the programs; in a dynamic build the modules carry their own
    libstdc++ dependency and the syslog-ng binary no longer depends on it itself.
    ([#1285](https://github.com/axoflow/axosyslog/pull/1285))

  * `light`: add a crash-recovery test for the reliable disk-buffer

    `SyslogNg.kill()` takes syslog-ng down with SIGKILL, and the new test checks that a restart replays the backlog
    a killed instance left in its reliable disk-buffer.
    ([#1298](https://github.com/axoflow/axosyslog/pull/1298))


## Other changes

  * `memory`: Non-cloned messages are now freed in the thread that allocated them, which improves throughput with
    several input threads. The `syslogng_events_allocated_bytes` gauge (`msg_allocated_bytes`) is now only
    registered at `stats(level(3))`, as updating it from every thread was a bottleneck.
    ([#1332](https://github.com/axoflow/axosyslog/pull/1332))

  * `syslog-ng-ctl`: Improved the performance of the `stats prometheus` and `stats csv` queries on busy hosts with many
    time series.
    ([#1371](https://github.com/axoflow/axosyslog/pull/1371))

  * `sources`: Lowered the per-message overhead of `$HOST_FROM` resolution.
    The resolved peer hostname is now reused within the same second, and resolving it no longer forces an extra
    clock read for every message.
    ([#1348](https://github.com/axoflow/axosyslog/pull/1348))

  * `loggen`: Sends messages to stream sockets in 64 KiB batches and generates them more efficiently, using ~6% of the CPU
    it needed before. The generated messages are unchanged.
    ([#1337](https://github.com/axoflow/axosyslog/pull/1337))

  * `network()`, `syslog()`, `file()`, `pipe()`, `program()`, `stdout()`: Lowered the CPU usage of destinations that write
    formatted lines, by reusing their buffers and writing up to `flush-lines()` messages with a single write. `pipe()`,
    `program()` and `stdout()` now batch their writes like `file()` does, instead of writing each message separately.
    ([#1335](https://github.com/axoflow/axosyslog/pull/1335))

  * `memory`: Cloned messages are now also freed in the thread that allocated them, which improves throughput when log
    paths fork and modify messages in their branches.
    ([#1388](https://github.com/axoflow/axosyslog/pull/1388))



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
