# Using elk from Python

In this chapter we use the `elk` Python package to build a simulated device, serve it from a background thread and test our own client code against it. The package is a `ctypes` layer over `libelk.so`.

Say you maintain a SCADA screen, a data logger or some control code that talks to a device (over Modbus, in the examples), and the real device is not on your desk. The package builds the device, serves it, lets the host program move its values, enforces the rules of the real controller, shows what your client does and turns it all into automated tests.

The [pumping station tutorial](../tutorial/tutorial-start.md) walks through one realistic program in config, C and Python. The complete Python program is [`examples/python/pump_station.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/pump_station.py), with a small Modbus TCP client, [`modbus_tcp.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/modbus_tcp.py), that stands in for your own client code.

The names of the classes and methods link to the \ref core.py "Python API" reference, which is generated from the docstrings of the package. The pages of this chapter do not repeat it.

## Install

The package is pure `ctypes` over `libelk.so` (`libelk.dylib` on macOS, `elk.dll` on Windows): no compiled extension, Python 3.9 or newer, Linux,
macOS, FreeBSD and Windows (against `elk.dll` from the [native build](../windows/windows-native.md), or inside
[WSL2](../windows/windows-linux.md#wsl2) with the Linux build). From a checkout:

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

\ref core.py "The API overview" lists where the package looks for the library and the limits it
inherits from the C library (16 devices and 8 endpoints per context).

## Run it

From a checkout, with the package built as above:

```bash
PYTHONPATH=python python3 examples/python/pump_station.py
```

The program runs every step of the tutorial in order, prints what they show and exits with status 0
when all its checks pass (each prints an `ok` line).

## The chapter in order

Read the pages in this order, or jump to the one you need:

1. [Devices and points](../library/library-device.md) builds the device: points of every kind, strings, behaviours, faults, file records, a FIFO, and devices from a config file.
2. [Serving](../library/library-serve.md) gives it endpoint options and a transport, and shows `serve` and probing.
3. [Host writes](../library/library-simulate.md) moves values from the program, and shows how a host write differs from a client write.
4. [Hooks](../library/library-hooks.md) reacts to clients: access and written hooks, point callbacks, a vendor function code, frame and connection hooks.
5. [Logs, control, threads and lifetimes](../library/library-lifetimes.md) says when to stop and who owns what.
6. [Testing](python-testing.md) turns the station into a `unittest` or pytest fixture.
7. [The Python client](../library/library-client.md) and [asyncio](python-asyncio.md) talk to a server from Python.

## Where next

You now have the package installed and a program that runs every step of the tutorial. [Devices and points](../library/library-device.md) is the first page of the chapter. The reference lists every class, and the C chapter shows what sits under the package.

- \ref core.py "Python API reference"
- [Pumping station tutorial](../tutorial/tutorial-start.md)
- [Embedding elk in C](../library/library-start.md)
- [Windows route](../windows/windows-route.md)
