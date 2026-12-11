`dbld`: The devshell image is now based on Ubuntu instead of Debian testing. Ubuntu builds its packages with frame
pointers, so `perf record --call-graph fp` can unwind through glibc and glib. The image also gains bpftrace, heaptrack
and sysstat.
