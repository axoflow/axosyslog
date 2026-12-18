`mqtt()` source: fix up to a minute of delay before reading new messages

After a second without incoming messages, the source waited `time-reopen()` (60 seconds by default) before
polling again. It now polls again right away; an explicit `fetch-no-data-delay()` still takes precedence.
