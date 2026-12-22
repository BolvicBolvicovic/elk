# Build from source

In this page we build elk from source, and then change the build: the compiler, the optimization
level, TLS and the config loader. Plain `make` is enough for most readers, so start there and come back
when you need an option.

The `vlib/` directory is a git submodule: clone with `git clone --recurse-submodules`, or run
`git submodule update --init` in an existing clone (`make` stops with a clear error otherwise).

```bash
make -j$(nproc)        # builds ./elk (TLS enabled when OpenSSL headers are found)
```

Compilation is safe to parallelize, so `-j$(nproc)` gives a faster clean build. When it ends, `./elk` exists in the directory.

## Compiler and linker

The default build prefers `clang`, falling back to `gcc` and then `cc`, and uses the system linker with
the hardening flags `-pie -Wl,-z,relro,-z,now`. `ccache` and `mold` are independent optional
speed-ups: `ccache` prefixes the chosen compiler when installed, and `-fuse-ld=mold` is used only when
mold is installed and the compiler accepts it (the project's own builds use all three). An explicit
`CC` or `LDFLAGS` from the environment or command line wins (for example, `CC=gcc make`); hardening
flags are still appended unless already present.

## Optimization: `BUILD`

`BUILD` controls optimization (`prod` by default, the hardened optimized build):

| Value | Effect |
|---|---|
| `make` / `make BUILD=prod` | `-O2` with `_FORTIFY_SOURCE=2`; the hardened production build |
| `make BUILD=dev` | `-O0` without `_FORTIFY_SOURCE`; faster rebuilds, with separate object files and automatic relinking when switching modes |

The vendored s7 config reader is always built at `-O0`: it only runs at startup and dominates compile
time. `CFLAGS` still overrides the complete flag set if you need a custom build.

For the fastest local iteration, use `BUILD=dev` (or its `make dev` shorthand), which keeps the default
toolchain and uses separate `-O0` objects:

```bash
make -j$(nproc) dev          # BUILD=dev
make -j$(nproc) dev tests    # BUILD=dev, plus the test suite
```

## TLS: `WITH_TLS`

`WITH_TLS` controls the OpenSSL dependency (`auto` by default):

| Value | Effect |
|---|---|
| `make` / `make WITH_TLS=auto` | TLS enabled only when `pkg-config --exists openssl` succeeds; behavior is unchanged on systems with OpenSSL development files |
| `make WITH_TLS=1` | Require TLS; fail immediately with a clear error if `pkg-config` or OpenSSL development files are missing |
| `make WITH_TLS=0` | No OpenSSL cflags or libraries: builds every transport except TLS (plaintext TCP, UDP, RTU and ASCII); TLS tests are skipped |

A no-TLS build rejects `(tls ...)` at config load time with `built without TLS support`, including in
`--check` mode. Serial, RTU, ASCII, UDP and plaintext TCP configs behave identically in both builds.
`make WITH_TLS=0 tests` runs the no-TLS test set; `make WITH_TLS=0 asan` and
`make WITH_TLS=0 CC=clang` work as expected. Documentation examples containing `(tls ...)` are skipped
by `tools/check_docs.sh examples` when checking a no-TLS binary.

`pkg-config` is `PKG_CONFIG` (default `pkg-config`; for `PLATFORM=win32` the cross toolchain's
`$(CROSS)pkg-config`, see [Native Windows build](windows/windows-native.md)).

## Config loader: `WITH_CONFIG`

`WITH_CONFIG=1|0` (default `1`) controls the config file loader. `make WITH_CONFIG=0` compiles without
`src/config` and the vendored s7, and builds only `libelk.a` and
`libelk.so` (there is no `elk` binary); the config functions of the C API then fail with `built
without config support`. `make WITH_CONFIG=0 tests` runs the tests that do not need config or the
binary. See [Embedding elk in C](library/library-start.md).

## Install

`make install` builds `elk` and both libraries and copies them under `$(DESTDIR)$(PREFIX)` (`PREFIX` defaults to `/usr/local`, `DESTDIR` to empty; `BINDIR`, `LIBDIR`, `INCLUDEDIR` and `DATADIR` can be overridden, for example `LIBDIR=/usr/lib64`):

| File | What |
|---|---|
| `bin/elk` | the binary (not with `WITH_CONFIG=0`) |
| `lib/libelk.a`, `lib/libelk.so` | the static and the shared library |
| `include/elk.h`, `include/elk_client.h`, `include/elk_protocols/modbus.h` | the C API (`elk.h` includes the other two) |
| `lib/pkgconfig/elk.pc` | the pkg-config file |
| `share/elk/profiles/*.scm` | the example profiles |
| `share/doc/elk/` | README, LICENSE, NOTICE and the user documentation |

```bash
sudo make install                            # /usr/local
make install PREFIX=/usr DESTDIR=/tmp/pkg    # staging for a package
make uninstall PREFIX=/usr/local             # removes the same files
```

`elk.pc` carries the prefix you installed to and the version of `include/elk.h`. A program is then built with `cc $(pkg-config --cflags elk) app.c $(pkg-config --libs elk)`, or with `pkg-config --static --libs elk` to link `libelk.a`, which also asks for `-lm` and, in a TLS build, for OpenSSL (`Requires.private: openssl`). If you install outside a directory pkg-config searches, set `PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig`.

The shared library's soname is plain `libelk.so`: while the library is pre-1.0 there is no versioned soname, so rebuild a program after upgrading, as for a static library. The `.pc` file of the [release tarball](../dev/release.md) is relative to its own location, so `PKG_CONFIG_PATH=<unpacked tarball>/lib/pkgconfig` works wherever it was unpacked. `make install` is for Linux, macOS and the BSDs (`PLATFORM=posix`); on macOS the shared library is `libelk.dylib`.

## macOS

On macOS, `make` builds `./elk` with Apple clang, on Intel and Apple Silicon (CI tests Apple Silicon only). The Apple linker needs no
hardening flags (PIE, relro and bind-now are its defaults), and archives get deterministic timestamps
through `ZERO_AR_DATE=1`. Four things differ from Linux:

- **TLS.** Install OpenSSL and pkg-config with Homebrew and point pkg-config at it: `PKG_CONFIG_PATH=$(brew --prefix openssl@3)/lib/pkgconfig`.
- **Tests.** `make tests WHAT=c` needs coreutils from Homebrew, because the runner uses `gtimeout`.
- **The shared library** is `libelk.dylib`, with the install name `@rpath/libelk.dylib`. The examples carry an `@loader_path` rpath; a program you build needs `-Wl,-rpath,<dir>` or `DYLD_LIBRARY_PATH`. `make lib-check` requires it to export only `elk_*` symbols (`nm -gU`), `make install` installs it instead of the `.so`, and `make python` copies it into the package.
- **Static linking.** macOS cannot link a fully static executable, so `pkg-config --static --libs elk` links `libelk.a` into your program while the system libraries (and OpenSSL, if you do not point at its static archives) stay dynamic.

Linux's bit-for-bit reproducible builds ([release](../dev/release.md)) are not claimed for macOS, and `make dist` stays Linux-only.

## FreeBSD and other BSDs

The Makefile needs GNU make: install `gmake` (`pkg install gmake pkgconf`) and run `gmake` wherever this
page says `make`. FreeBSD's base clang and OpenSSL are enough: `gmake` builds `./elk`, and `gmake tests WHAT=c`
runs the C tests, including the shared and static library, the examples and an install check.

`-lutil` is linked for `openpty` and `-pthread` for the threads of the tests and examples; a program linking
`libelk.a` gets `-lutil` from `pkg-config --static`. `make install` and the Python package
(`make python-tests`, against `libelk.so`) work as on Linux. The PTY checks of the modem lines (RTS) are
skipped on FreeBSD, whose PTYs refuse them in a way the tests cannot tell from a real failure.

CI builds and tests FreeBSD in a VM. DragonFly, NetBSD and OpenBSD share the code paths but are untested.

## Libraries, Python, Windows

- `make lib` builds the static and shared libraries; see [Embedding elk in C](library/library-start.md).
- `make python` builds the package; see [Embedding elk in C and Python](library/library-start.md).
- `make PLATFORM=win32 WITH_TLS=0` cross-compiles the [native Windows build](windows/windows-native.md).

## Running the tests

`make tests` builds both `elk` (used by integration tests)
and `elk-tests`, and `lib-check`, and runs the tests through `tools/run_tests.sh`, which runs each test by
name in its own process (a crash or hang stays in one test) and fails if any one fails. A test that cannot run here (no IPv6 loopback, no serial pair) calls `TS_SKIP(reason)`: it passes, and the summary line counts it as `skipped`. `tests/tcp_server.c` and the other `*_server.c` integration files start the real binary on a private
loopback port and exercise the documented protocol behaviour of each transport (routing, exceptions,
faults, connection limit, malformed frames and datagrams); override the binary with `ELK_BIN`. Tests run in parallel with
`RUN_TESTS_JOBS` workers (default `nproc`) through `xargs -P`, one test per process; integration tests
pick free ports, so no two tests share a resource. The queue is ordered slowest first from the
durations of the previous run (`BIN.times`, or `RUN_TESTS_TIMES`); new tests go first.
`make tests` is a dispatcher over the scopes in `WHAT` (`c`, `python`, `docs`, `webui`, `wasm`, `all`, `auto`): `c` is the run
described above, `python` runs `python-tests` and `python-examples`, `docs` runs `make docs` and
`tools/check_docs.sh examples`, `webui` runs the Node tests of the shared web UI modules (`tests/webui`, see
[the web UI](../dev/webui.md)). `auto` (the local default) chooses the scopes from the files changed versus the
merge base with `origin/main` plus uncommitted and untracked files (`tools/changes.sh scope`, which prints its
choice); when the `CI` environment variable is set the default is `c`, and CI jobs for Python and docs keep their
own targets. `SUITES=a,b` limits the `c` scope to those vtest suites (`RUN_TESTS_SUITES` for `run_tests.sh`).

`make asan` runs the tests under AddressSanitizer and UBSan (the vendored s7 interpreter is excluded from instrumentation). The
suite includes network integration tests that start the real server on loopback; set `ELK_BIN` to test a different binary.
`make fuzz-run` fuzzes the frame parsers, `tools/modbus_probe.py load` load-tests a running server, and `examples/interop/` checks elk
against the independent pymodbus client stack (see [Architecture](../dev/build-and-tests.md)). Every test runs in its own
process; durations of the last run are kept in `elk-tests.times` / `elk-asan-tests.times` (ignored by git, removed by `make clean`).

Before pushing, run `make tests WHAT=all`. The full list of checks, including the feature and platform matrix, is in section 4 of
[AGENTS.md](https://github.com/BolvicBolvicovic/elk/blob/main/AGENTS.md).

## Packaging and releases

Packaging, reproducible builds and the release process are maintainer topics, described in
[Release process](../dev/release.md). Running the tests is described in
[Running the tests](#running-the-tests), and the contribution rules are in
[Contributing](https://github.com/BolvicBolvicovic/elk/blob/main/CONTRIBUTING.md). If you only wanted a working `./elk`, go back to
[Get started](get-started.md) and run your first device.
