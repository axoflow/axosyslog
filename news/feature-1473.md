destinations: Added the `delay()` option

It holds back messages in the queue of the destination for the specified number of seconds, for example to send
everything again later. Use a disk buffer or a `log-fifo-size()` that is large enough for the messages waiting.
