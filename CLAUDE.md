# AxoSyslog

## Building and testing

Build and test **only** through `.claude/bin/axosyslog-build` — do not run
`autogen.sh`/`configure`/`make`/`cmake`/`ninja`/`dbld/rules` directly. It builds
out-of-tree in `build/`, installs to `build/install/`, and runs the installed
binary. Full flag reference: `axosyslog-build -h`.

```sh
export PATH="$PWD/.claude/bin:$PATH"
axosyslog-build            # cmake + clang + lld + ninja + JIT + ASan (default)
axosyslog-build --check    # ... then the unit tests
axosyslog-build --light    # ... then the light/e2e suite
axosyslog-build autotools  # release/packaging build instead
```

- **Run the installed binary** `build/install/sbin/syslog-ng`, never the
  build-tree `build/syslog-ng/syslog-ng` — the latter misses runtime libraries
  and does not match how syslog-ng really executes (module path, persist/control
  sockets). `axosyslog-build` installs and runs from the prefix for you.
- **dbld builds always use the devshell image**: pass `--image=devshell`
  instead of relying on dbld's `DEFAULT_IMAGE`, which may lack
  development headers (e.g. valgrind).
- **Every mode works from a linked git worktree**, dbld included: `dbld/rules`
  mounts a worktree at its host path (plus the main checkout's `.git`) and
  symlinks `/source` to it, so the relative submodule paths git records still
  resolve in the container. That needs an image without `VOLUME /source`; if
  the container refuses to start from a worktree, rebuild the image with
  `./dbld/rules image-<os>`. The dbld binary lands in `dbld/install/` and is
  linked against the container's `/install` prefix, so it only runs inside the
  container; `axosyslog-build` smoke-tests it there via `./dbld/rules run`.
- **One build mode per tree.** Mixing modes regenerates `lib/ivykis` with a
  different libtool and corrupts it. `git status` and `git submodule status`
  both stay clean (the regenerated files are gitignored and `.gitmodules` sets
  `ignore = dirty`); the tell-tale is `lib/ivykis/configure~` and
  `config.h.in~` backup files. Switching modes needs `--clean`, which also
  runs the ivykis recovery.
- **Switching flavors rebuilds the tree from scratch** (e.g. `--monolithic`,
  `--no-cpp`, `--llvm-static`, `--optimize`, a different dbld `--image`): the
  wrapper records the flavors next to the configure result and implies
  `--clean` when they differ, or when a tree has no record. Every build has to
  repeat the flavors it wants; a plain rebuild of an `--optimize` tree without
  `--optimize` switches it back to a debug build. In dbld mode `--clean` also
  empties `dbld/install/`, which `dbld/rules clean` leaves alone; a monolithic binary
  would otherwise dlopen the shared modules a previous dynamic build left
  there and abort on doubly registered protobuf extensions. The runtime data
  in `dbld/install/etc/` and `dbld/install/var/` is kept.
- **autotools and dbld builds are debug builds** (`--enable-debug`): `-O0`, or
  `-O1` with a sanitizer, which autotools enables by default. Benchmarks and
  profiles need `--optimize`, which configures with `--disable-debug` and
  without a sanitizer instead: `-O2 -g -fno-omit-frame-pointer`, like a release
  build. It rejects an explicit `--sanitizer=address` etc. `-O2` on top of
  `--enable-debug` is not enough: `SYSLOG_NG_ENABLE_DEBUG` keeps asserts and
  filterx allocator poisoning, a 64 KiB `memset` per message.
