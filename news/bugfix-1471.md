`network()`, `syslog()`, threaded destinations: Fixed messages being sent out of order from the memory queue, when the
ones not acknowledged yet had to be sent again, for example because the connection was broken.
