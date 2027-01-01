`filterx`: Fixed JIT compiled blocks where a variable could not be read again after a failed read. `failure_info()`
did not list the real error, and a block could fail that succeeds without JIT.
