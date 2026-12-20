# Windows build

`make PLATFORM=win32 WITH_TLS=0` cross-compiles a native Windows build on Linux with MinGW-w64 GCC
(GNU C extensions rule out MSVC); it covers the network transports and COM ports, not PTYs, the `*_fd` transports or TLS. Users get it through
[Windows](../user/windows/windows-route.md), which also documents Docker Desktop and WSL2 (including
serial adapters through usbipd-win).

- `src/os/os_*_win32.c`: `os_error` (`WSAGetLastError`, `FormatMessage`), `os_socket` (Winsock 2:
  `WSAStartup` on every socket creation, since it is reference counted; `ioctlsocket` `FIONBIO` plus a
  non-inheritable handle for nonblocking and close-on-exec; `SO_EXCLUSIVEADDRUSE` instead of
  `SO_REUSEADDR`; UDP `SIO_UDP_CONNRESET` off and `WSAEMSGSIZE` reported as cap + 1), `os_wait`
  (a sockets-only table is one `WSAPoll` in 50 ms slices, so the console handler's interrupt flag is
  seen like `EINTR`; a table with COM ports polls each run of sockets with `WSAPoll(0)` and each port
  directly, then waits with `WaitForMultipleObjects` on the ports' events plus one `WSAEventSelect`
  event for all sockets, in the same slices; deadlines use the `QueryPerformanceCounter` clock, since
  `GetTickCount` steps of 16 ms are too coarse for an RTU frame gap), `os_time` (`QueryPerformanceCounter`,
  `GetSystemTimePreciseAsFileTime`) and `os_console` (`SetConsoleCtrlHandler`). `os_socket_t` is the
  handle type (`uintptr_t` on Windows), compared only through `os_socket_valid()` and
  `OS_SOCKET_INVALID` outside `src/os`.
- `os_serial_win32.c` keeps up to 32 open COM ports in fixed slots; an `os_serial_t` is
  `0x40000000 + slot` (a positive int far above any `SOCKET` value), so it goes into an
  `os_wait_entry_t` as is. Open: `CreateFile` (`COMn`, opened as `\\.\COMn`; a path starting with
  `\\` is used as is) with `FILE_FLAG_OVERLAPPED`, the line format through `SetCommState` (no flow
  control, RTS/DTR held on), `COMMTIMEOUTS` `{MAXDWORD, 0, 0}` so reads return at once,
  `SetCommMask(EV_RXCHAR)` and `PurgeComm`. Reads ask `ClearCommError` for `cbInQue` and read only
  that much (Wine lets an empty overlapped read wait); while nothing is queued one overlapped
  `WaitCommEvent(EV_RXCHAR)` stays pending and its event is the readable signal. Writes copy into a
  1 KiB per-port buffer and start one overlapped `WriteFile`; the port is writable again when it
  completes, and close waits up to 500 ms for the last write. A port whose comm events fail (Wine on
  a PTY) is polled every 1 ms instead. PTY modes fail with `PTY mode is not available on Windows`;
  `os_serial_fd_supported()` is false (also in the wasm stub `os_serial_wasm.c`), so the `*_fd`
  modes are rejected. A host loop cannot watch a COM port (`os_wait_watchable()`): on Windows
  `elk_poll_fds()` leaves them out and cap `timeout_ms` to 1 ms.
- vlib arenas use their `VirtualAlloc` backend.
- Toolchain: the MinGW `printf` format attribute is the old MSVCRT dialect, so `-Wno-format` applies
  to this platform and the Linux build keeps the format checks; `_FORTIFY_SOURCE=2` and
  `-fstack-protector-strong` link against MinGW's static libssp; `elk.exe` links `-static` with
  `--dynamicbase --nxcompat --high-entropy-va`, next to `libelk.win32.a`, `elk.dll` (+
  `libelk.dll.a`) and `elk-tests.exe`. `elk.dll` links `-static` too, so OpenSSL and
  the MinGW runtime are inside it.
- TLS: `net_tls.c` is the same file on both platforms (its BIO does I/O through `os_socket_send()`/
  `os_socket_recv()` on an `os_socket_t`). `PKG_CONFIG` defaults to `$(CROSS)pkg-config`, so
  `WITH_TLS=auto` never picks the build host's OpenSSL for a cross build, and the OpenSSL libraries
  come from `pkg-config --static` because every Windows link is static.
- Stop request: besides the console events, `os_console_on_stop()` creates the named event
  `Local\\elk-stop-<pid>` and a thread that waits for it; signalling it is the same as Ctrl-C and
  needs no shared console (the test harness uses it, `tests/tests_utils/test_support_win32.c`).
- Tests: `TESTS_POSIX_ONLY` in the Makefile lists only what needs a PTY or termios (`ascii_cli.c`,
  `rtu_cli.c`, `rtu_server.c`, `serial.c`). Everything else builds for Windows,
  including `tests/serial_pair.c` (a server on one end of a null-modem pair and a client on the other,
  RTU and ASCII; the round trips run only when `ELK_TEST_SERIAL_PAIR="A,B"` names the two ends).
  `tests/tests_utils/test_support.c` is the portable half (sockets, frames, free ports) and
  `test_support_win32.c` the Windows half (`CreateProcess` with only the three standard handles
  inherited and a kill-on-close job object instead of `fork`, the stop event instead of `SIGTERM`,
  temporary files in `%TEMP%`, `ts_exec()` for command-line tests without a shell, a loopback
  `socketpair`). `tests/tests_utils/test_os.h` (reached through the shims in
  `tests/tests_utils/compat/`, which only the Windows build puts on the include path) maps the POSIX
  socket and descriptor names the tests use (`close`, `read`, `write`, `poll`, `setsockopt`, `SHUT_WR`, ...)
  and the wait-status macros (a status is the plain exit code) onto Winsock. Tests that only make
  sense on Linux (`/proc`, `RLIMIT_NOFILE`, a forked child that receives SIGTERM) are guarded by
  `#ifndef _WIN32` inside their file. Test-only code may include OS headers; the `src/os` rule is for `src/`.
- CI: job `windows-native` (`windows-latest`, MSYS2 MinGW-w64 with `CROSS=` empty and MSYS2's
  OpenSSL, `WITH_TLS=1`) builds, checks that `elk.exe` and `elk.dll` import no `lib*.dll`, runs
  the C tests through the same `tools/run_tests.sh` (MSYS2 `timeout`/`xargs`), the Python package
  tests and examples against `elk.dll` (`PYTHON=python`), and the pymodbus interop against
  `elk.exe` in all six network transports. Job `windows-cross` stays: it is the quick Linux-hosted
  cross-build check (`tools/win32_check.sh`: unit tests under Wine, `elk.exe` in every mode with the native
  `--health`, `modbus_probe.py` and pymodbus, and the `serial_pair` suite over COM5/COM6, which
  `tools/serial_pair.py --wine-prefix DIR --com 5,6` links to two bridged PTYs, with `WITH_TLS=0`), it needs no Windows runner and it is what to run locally
  without Windows. Both are gated by the `changes` job like the other build jobs.
- Release: the zip, its SBOM and `SHA256SUMS` are described in [Windows zip](release.md#windows-zip).
