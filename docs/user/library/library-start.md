# Embedding elk in C and Python

In this chapter we link the elk library into our own program. By the end, the program creates devices, serves them from its own loop, moves their values, and reacts to what clients do, so it can stand in for whatever a device talks to.

The `elk` binary is one front end. The same code is a static and a shared library with a small C API, and the [pumping station tutorial](../tutorial/tutorial-start.md) builds one realistic program with it, step by step, with the C code next to the config and the Python version. The pages of this chapter explain what that program uses; the @ref elk.h "C API reference" lists every call. From Python the same calls are in the `elk` package, a `ctypes` layer over `libelk.so` ([install it below](#install-the-python-package)).

## The chapter in order

Every page covers C and Python together: the library under both is the same, so a page shows the C code and the Python code side by side (in tabs), and the Python names link to the \ref core.py "Python API" reference, which is generated from the docstrings of the package. Read the pages in this order, or jump to the one you need:

1. [Building from options](library-build.md) describes a whole context as data: `elk_build()` and the static `elk_options_t`.
2. [Devices and points](library-device.md) builds the device: points of every type, behaviours, faults, file records and FIFOs, and devices that come from a config file.
3. [Endpoints](library-serve.md) serves it: the options, several endpoints, your own loop or event loop, probing, and the HTTP endpoint.
4. [Host writes](library-simulate.md) moves values from the program, and shows how a host write differs from a client write.
5. [Hooks](library-hooks.md) reacts to clients: access and written hooks, point callbacks, vendor function codes, frame and connection hooks.
6. [Logging, shutdown, lifetimes and threading](library-lifetimes.md) says when to stop and who owns what.
7. [The client](library-client.md) turns the program into a client of a server or a broker, and [remotes](library-remotes.md) put a real PLC behind a simulated device.
8. [Serving MQTT](library-mqtt-serve.md) and [talking to a broker](library-mqtt-client.md) cover MQTT.
9. In Python only, [testing](../python/python-testing.md) turns the station into a `unittest` or pytest fixture and [asyncio](../python/python-asyncio.md) runs it in an event loop.

## Install the Python package

The Python package is a pure `ctypes` layer over the same library (`libelk.so`, `libelk.dylib` on macOS, `elk.dll` on Windows): no compiled extension, Python 3.9 or newer, on Linux, macOS, FreeBSD and Windows (against `elk.dll` from the [native build](../windows/windows-native.md), or inside [WSL2](../windows/windows-linux.md#wsl2) with the Linux build). Say you maintain a SCADA screen, a data logger or some control code that talks to a device and the real device is not on your desk: the package builds the device, serves it, lets the host program move its values, enforces the rules of the real controller, shows what your client does and turns it all into automated tests. From a checkout:

```bash
make python              # builds libelk.so and copies it into python/elk/
pip install ./python     # the wheel contains the library
```

or point the package at any library build without installing it:

```bash
make lib
ELK_LIB=$PWD/libelk.so PYTHONPATH=python python3 -c "import elk; print(elk.library_version())"
```

```text
0.0.1
```

\ref core.py "The API overview" lists where the package looks for the library and the limits it inherits from the C library (16 devices and 8 endpoints per context). The complete Python program of the tutorial is [`examples/python/pump_station.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/pump_station.py), with a small Modbus TCP client, [`modbus_tcp.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/modbus_tcp.py), that stands in for your own client code.

## Build and link

You need two things. The first is the header [`include/elk.h`](https://github.com/BolvicBolvicovic/elk/blob/main/include/elk.h), which is the whole API and needs only `<stdint.h>`, `<stdbool.h>` and `<stddef.h>`. It includes [`include/elk_client.h`](https://github.com/BolvicBolvicovic/elk/blob/main/include/elk_client.h), which holds the client calls (`elk_client_*`), and [`include/elk_protocols/modbus.h`](https://github.com/BolvicBolvicovic/elk/blob/main/include/elk_protocols/modbus.h), which holds the calls that only make sense for Modbus (`elk_modbus_*`), so a program includes `elk.h` alone and installs these files. The second is the library, either static (`libelk.a`) or shared (`libelk.so`, `libelk.dylib` on macOS). Both contain the whole simulator, including the config parser, so nothing else of elk is needed, and the shared library exports only `elk_*` symbols.

The release tarball ships them as `lib/libelk.a`, `lib/libelk.so`, `include/elk.h`, `include/elk_client.h` and `include/elk_protocols/`. From a source checkout, build them with

```bash
make -j$(nproc) lib          # libelk.a and libelk.so in the repository root
```

Then compile your program against the header and link the library you chose. Assuming the tarball layout (`include/` and `lib/` next to each other; in a checkout use `-Iinclude` and `-L.`):

```bash
# static: the library is part of your executable; add what it needs (-lm, and OpenSSL when the library was built with TLS)
cc -Iinclude pump_station.c lib/libelk.a -lm -lssl -lcrypto -o pump_station

# shared: the library is found when the program starts, here next to it through an rpath
cc -Iinclude pump_station.c -Llib -lelk -Wl,-rpath,'$ORIGIN/lib' -o pump_station
```

With `pkg-config` the flags come from `elk.pc`, which [`make install`](../building.md#install) writes (the release tarball has it in `lib/pkgconfig/`; point `PKG_CONFIG_PATH` at that directory, or install into a prefix pkg-config already searches):

```bash
cc $(pkg-config --cflags elk) pump_station.c $(pkg-config --libs elk) -o pump_station            # shared
cc $(pkg-config --cflags elk) pump_station.c $(pkg-config --static --libs elk) -o pump_station   # --static also adds -lm and OpenSSL
```

Two build options change what the library does. A library built without TLS (`make WITH_TLS=0`) needs neither `-lssl` nor `-lcrypto`, and creating an endpoint with `tls.enabled` fails with an error. A library built without the config loader (`make WITH_CONFIG=0`) has the same header and symbols, but @ref elk_load_config "elk_load_config()" returns `ELK_ERR_UNSUPPORTED` with `built without config support` in `elk_last_error()`. [Build from source](../building.md) lists every option.

With a shared library, `LD_LIBRARY_PATH` works instead of the rpath. The version is available at run time from @ref elk_version "elk_version()" and at compile time from `ELK_VERSION_MAJOR`, `ELK_VERSION_MINOR` and `ELK_VERSION_PATCH`.

The tutorial program is POSIX (it uses `fork` and `poll`); the library API is the same in the [native Windows build](../windows/windows-native.md).

## Run it

Build the tutorial program ([the tutorial](../tutorial/tutorial-start.md)) with one of the commands above (from a checkout, with `examples/tutorial/pump_station.c` as the source) and run it for a few seconds:

```bash
./pump_station --seconds 7 --port 1502
```

```text
elk 0.0.1 pump station
device "pump-station", unit 1: 3 holding, 6 input, 1 coil, 3 discrete points
serving 1 device(s) on 127.0.0.1:1502
self-check: elk_modbus_probe answered
press Ctrl-C to stop
level 2.55 m, pump ON, events 3, client writes 0 ok / 0 refused
level 2.55 m, pump off, events 6, client writes 0 ok / 0 refused
level 2.25 m, pump ON, events 9, client writes 0 ok / 0 refused
stopping
```

While it runs, point your client at `127.0.0.1:1502`, unit 1. The Python program runs every step of the tutorial in order, prints what they show and exits with status 0 when all its checks pass (each prints an `ok` line):

```bash
PYTHONPATH=python python3 examples/python/pump_station.py
```

The options belong to the tutorial program, not to elk; its own `main()` parses them:

- `--port N` sets the Modbus TCP port and `--seconds N` stops the program after N seconds (the default is to run until Ctrl-C).
- `--speed X` (default 10) scales the simulated time.
- `--self-test` makes the program its own Modbus client: it serves the station, sends a series of requests to itself, prints one `ok` or `FAIL` line for each check and exits 0 when every check passed. The tutorial quotes those lines to show what each API call does on the wire.
- `--config FILE` loads a config file first (see [devices and points](library-device.md#building-the-device-from-a-config-file)), `--unit N` moves the station to another unit id so it can coexist with the devices of that file, `--http PORT` turns on the web UI and `--verbose` logs every request.

## Where next

You now have the library linked and a program that serves a station. [Building from options](library-build.md) is the next page: it describes a whole context in one value. The API reference lists every call, and the tutorial runs the same program step by step.

- @ref elk.h "C API reference"
- \ref core.py "Python API reference"
- [Pumping station tutorial](../tutorial/tutorial-start.md)
- [Config reference](../config/format.md)
