FilterX `cache_json_file()`: Fixed not loading the new version of the JSON file if it was changed again within the same
second, or if it was replaced with an older file. AxoSyslog kept using the previous version until the next change.
