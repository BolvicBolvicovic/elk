# Native Windows build (experimental)

In this page you download and run a native `elk.exe`, which runs the network transports and serial COM ports without WSL2 or Docker, and `elk.dll` for embedding it from C or Python. It is experimental: the network transports and TLS are tested on Windows, COM ports under Wine.

## Download

The release assets include `elk-<version>-windows-x86_64.zip` (with a `.spdx.json` SBOM and an entry in `SHA256SUMS`). It unpacks to one directory:

| Path | Content |
|---|---|
| `bin/elk.exe`, `bin/elk.dll` | the simulator and the shared library, both with TLS (OpenSSL linked in, no MinGW or OpenSSL DLLs needed) |
| `lib/libelk.dll.a`, `lib/libelk.a` | import library for `elk.dll` and the static library (MinGW-w64) |
| `include/elk.h`, `include/elk_client.h`, `include/elk_protocols/modbus.h` | the C API |
| `profiles/`, `docs/` | example configs and these pages |
| `README.md`, `LICENSE`, `NOTICE.md` | |
| `licenses/openssl/LICENSE.txt` | OpenSSL's licence (Apache-2.0) |

The static library does not contain OpenSSL: a program that links `lib/libelk.a` also links
OpenSSL itself (`pkg-config --static --libs openssl` gives the libraries).
`elk.dll` needs nothing besides Windows.

The Python package finds `elk.dll` next to its sources or through `ELK_LIB`. The programs use Winsock 2 and need Windows 10 or later (or Wine).

## Build it yourself

If you want a build that the release zip does not give you, `make PLATFORM=win32 WITH_TLS=0` builds it with MinGW-w64, cross-compiling from Linux (`x86_64-w64-mingw32-gcc`, `x86_64-w64-mingw32-ar`). `CROSS=` selects another toolchain prefix, and an empty `CROSS=` uses the plain `gcc` and `ar` of an MSYS2 MinGW shell on Windows.

The build produces `elk.exe` (statically linked, it needs no MinGW DLLs), `libelk.win32.a`, `elk.dll` with its import library `libelk.dll.a`, and `elk-tests.exe`.

`WITH_TLS=1` adds TLS with OpenSSL, found through the toolchain's `pkg-config`
(`x86_64-w64-mingw32-pkg-config` when cross-compiling, plain `pkg-config` with `CROSS=`), and
`WITH_TLS=auto` (the default) turns it on when that finds OpenSSL. OpenSSL is linked statically into
both `elk.exe` and `elk.dll`, so neither needs an OpenSSL DLL. In an MSYS2 MINGW64 shell:

```sh
pacman -S make mingw-w64-x86_64-gcc mingw-w64-x86_64-openssl mingw-w64-x86_64-pkgconf
make PLATFORM=win32 CROSS= WITH_TLS=1
```

## What works

| | Native Windows build |
|---|---|
| `tcp`, `udp`, `rtu-tcp`, `rtu-udp`, `ascii-tcp`, `ascii-udp` | yes |
| `(http ...)` endpoint, `--health`, config checks, the C library | yes |
| TLS (`(tls ...)`, TLS clients and remotes) | yes (the release zip, or a build with OpenSSL: `WITH_TLS=1`) |
| Serial ports (`rtu-device`, `ascii-device`, serial client transports and remotes) | yes, with `(path "COM3")`; see [Serial ports](#serial-ports) |
| PTY transports (`rtu-pty`, `ascii-pty`) | no: PTYs do not exist on Windows (`RTU PTY mode is not available on Windows`) |
| `rtu-fd`, `ascii-fd` (embedding) | no: rejected with `fd transport is not supported on this platform` |
| Python package | yes, against `elk.dll` |

Ctrl-C, Ctrl-Break and closing the console stop the server cleanly. So does signalling the named event `Local\elk-stop-PID` (`PID` is the process id; `OpenEvent` and `SetEvent`), which works from any process of the same session, for example a service wrapper or a test harness, without sharing a console. UDP behaves like on Linux:
a datagram longer than the protocol allows is dropped and the server keeps serving, and an ICMP port
unreachable from a vanished client does not disturb it.

## Serial ports

`(path "COM3")` names the port; `COM10` and above work the same way (elk opens them as
`\\.\COM10`), and a path that already starts with `\\` is used as is. The port number of a USB
adapter is shown in Device Manager under "Ports (COM & LPT)", next to the adapter's name.

```scheme
(endpoint "rtu-device"
  (link serial) (modbus rtu)
  (path "COM3")
  (baud 19200)
  (parity even))
```

The line settings are the same as on Linux: `(baud N)` (omitted keeps the port's current speed, and
RTU then takes its timing from it), `(data-bits 7|8)`, `(parity none|even|odd|mark|space)` and
`(stop-bits 1|2)`. There is no flow control: RTS and DTR are held on and XON/XOFF is off. A port that
does not exist or is held by another program fails at start-up, for example
`cannot open RTU device 'COM7': The system cannot find the file specified.`

Windows has no low-latency request for serial ports, so with `(char-timing on)` elk logs a warning
and dates characters as late as the driver delivers them. For a USB adapter with an FTDI chip, lowering
the latency timer in Device Manager (the port's Properties, Port Settings, Advanced) helps.

When you embed the library and drive a server from your own event loop, COM ports are not in the list
`elk_poll_fds()` returns; see [Driving the context from your own event loop](../library/library-serve.md#driving-the-context-from-your-own-event-loop).

## How it is tested

The unit and integration tests run natively on Windows with TLS (every network transport, TLS servers and
clients, the command line, the Python package and the pymodbus interoperability script) and again
without TLS under Wine on Linux. COM ports are tested under Wine, where two linked Linux PTYs play a
null-modem cable between COM5 and COM6: a server on one end, a client on the other, in RTU and ASCII.
Only the tests that need a PTY or termios stay Linux-only.

## Where next

If the native build does not fit, the route page lists the other ways to run elk on Windows, and the build page shows how to build it yourself.

- [Running elk on Windows](windows-route.md)
- [Build from source](../building.md)
