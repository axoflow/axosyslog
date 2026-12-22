FilterX `cache_json_file()`: Fixed a write into the result of the function, such as
`cache_json_file("lookup.json").key = $MSG;`, which changed the cached JSON for later messages or crashed AxoSyslog.
