# Build from source

`make` builds `./mogbus`. This page lists the build options: compiler, optimization level, TLS and the config loader.

The `vlib/` directory is a git submodule: clone with `git clone --recurse-submodules`, or run
`git submodule update --init` in an existing clone (`make` stops with a clear error otherwise).

```bash
make -j$(nproc)        # builds ./mogbus (TLS enabled when OpenSSL headers are found)
```

Compilation is safe to parallelize, so `-j$(nproc)` gives a faster clean build.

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

The vendored s7 config parser is always built at `-O0`: it only runs at startup and dominates compile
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
`src/config`, `src/server/server_config.c` and the vendored s7, and builds only `libmogbus.a` and
`libmogbus.so` (there is no `mogbus` binary); the config functions of the C API then fail with `built
without config support`. `make WITH_CONFIG=0 tests` runs the tests that do not need config or the
binary. See [Embedding mogbus in C](library/library-start.md).

## Install

`make install` builds `mogbus` and both libraries and copies them under `$(DESTDIR)$(PREFIX)` (`PREFIX` defaults to `/usr/local`, `DESTDIR` to empty; `BINDIR`, `LIBDIR`, `INCLUDEDIR` and `DATADIR` can be overridden, for example `LIBDIR=/usr/lib64`):

| File | What |
|---|---|
| `bin/mogbus` | the binary (not with `WITH_CONFIG=0`) |
| `lib/libmogbus.a`, `lib/libmogbus.so` | the static and the shared library |
| `include/mogbus.h` | the whole C API |
| `lib/pkgconfig/mogbus.pc` | the pkg-config file |
| `share/mogbus/profiles/*.scm` | the example profiles |
| `share/doc/mogbus/` | README, LICENSE, NOTICE and the user documentation |

```bash
sudo make install                            # /usr/local
make install PREFIX=/usr DESTDIR=/tmp/pkg    # staging for a package
make uninstall PREFIX=/usr/local             # removes the same files
```

`mogbus.pc` carries the prefix you installed to and the version of `include/mogbus.h`. A program is then built with `cc $(pkg-config --cflags mogbus) app.c $(pkg-config --libs mogbus)`, or with `pkg-config --static --libs mogbus` to link `libmogbus.a`, which also asks for `-lm` and, in a TLS build, for OpenSSL (`Requires.private: openssl`). If you install outside a directory pkg-config searches, set `PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig`.

The shared library's soname is plain `libmogbus.so`: while the library is pre-1.0 there is no versioned soname, so rebuild a program after upgrading, as for a static library. The `.pc` file of the [release tarball](../dev/release.md) is relative to its own location, so `PKG_CONFIG_PATH=<unpacked tarball>/lib/pkgconfig` works wherever it was unpacked. `make install` is for Linux, macOS and the BSDs (`PLATFORM=posix`); on macOS the shared library is `libmogbus.dylib`.

## macOS

`make` builds `./mogbus` with Apple clang, on Intel and Apple Silicon. The Apple linker needs no hardening
flags (PIE, relro and bind-now are its defaults), and archives get deterministic timestamps through
`ZERO_AR_DATE=1`. For TLS install OpenSSL and pkg-config with Homebrew and point pkg-config at it
(`PKG_CONFIG_PATH=$(brew --prefix openssl@3)/lib/pkgconfig`). `make tests WHAT=c` runs the C tests; install
coreutils with Homebrew first (the runner uses `gtimeout`). `make lib` also builds the shared library
`libmogbus.dylib` (install name `@rpath/libmogbus.dylib`; the examples carry an `@loader_path` rpath, a program
you build needs `-Wl,-rpath,<dir>` or `DYLD_LIBRARY_PATH`), and `make lib-check` requires it to export only
`mogbus_*` symbols (`nm -gU`). `make install` installs `libmogbus.dylib` instead of the `.so`. macOS cannot link
a fully static executable, so `pkg-config --static --libs mogbus` there links `libmogbus.a` into the program
while the system libraries (and OpenSSL, if you do not point at its static archives) stay dynamic.
`make python` copies `libmogbus.dylib` into the package. Linux's bit-for-bit reproducible builds
([release](../dev/release.md)) are not claimed for macOS, and `make dist` stays Linux-only.

## FreeBSD and other BSDs

The Makefile needs GNU make: install `gmake` (`pkg install gmake pkgconf`) and run `gmake` wherever this page
says `make`. FreeBSD's base clang and OpenSSL are enough (`gmake` builds `./mogbus`, `gmake tests WHAT=c` runs the
C tests, including the shared and static library, the examples and an install check); `-lutil` is linked
for `openpty` and `-pthread` for the threads of the tests and examples (a program linking `libmogbus.a`
gets `-lutil` from `pkg-config --static`). `make install` and the Python package (`make python-tests`, against `libmogbus.so`) work as on Linux;
PTY checks of the modem lines (RTS) are skipped on FreeBSD, whose PTYs refuse them in a way the tests cannot
tell from a real failure. CI builds and tests FreeBSD in a VM. DragonFly, NetBSD and OpenBSD share the code paths but are untested.

## Libraries, Python, Windows

- `make lib` builds the static and shared libraries; see [Embedding mogbus in C](library/library-start.md).
- `make python` builds the package; see [Using mogbus from Python](python/python-start.md).
- `make PLATFORM=win32 WITH_TLS=0` cross-compiles the [native Windows build](windows/windows-native.md).

## Packaging and releases

Packaging, reproducible builds and the release process are maintainer topics, described in
[Release process](../dev/release.md). Running the tests and the other checks is described in
[Contributing](../../CONTRIBUTING.md).
