# Using elk from Python

Build simulated devices in Python, serve them from a background thread and test your own client code against them, with a `ctypes` package over `libelk.so`.

You maintain a SCADA screen, a data logger or some control code that talks to a device (over Modbus, in the examples), and the
real device is not on your desk. The `elk` Python package builds the device, serves it, lets the
host program move its values, enforces the rules of the real controller, shows what your client does
and turns it all into automated tests. The [pumping station tutorial](../tutorial/tutorial-start.md)
walks through one realistic program in config, C and Python; the complete Python program is
[`examples/python/pump_station.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/pump_station.py),
with a small Modbus TCP client,
[`modbus_tcp.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/modbus_tcp.py),
that stands in for your own client code.

The names of the classes and methods link to the \ref core.py "Python API" reference, which is
generated from the docstrings of the package; these pages do not repeat it.

## Pages

- [Devices and points](python-device.md): points of every kind, strings, behaviours (ramp, sine, lag, noise, degradation), faults, machines and actions from config text, file records, a FIFO, a device from a config file.
- [Serving](python-serve.md): endpoint options and transports, `serve`, probing.
- [Host writes](python-simulate.md): host writes against client writes.
- [Hooks](python-hooks.md): the device-wide access and written hooks, the per-point on-read/on-write callbacks, a vendor function code, frame and connection hooks.
- [Logs, control, threads and lifetimes](python-lifetimes.md)
- [Testing](python-testing.md): unittest and pytest fixtures.
- [The Python client](python-client.md) and [asyncio](python-asyncio.md).

## Install

The package is pure `ctypes` over `libelk.so` (`libelk.dylib` on macOS): no compiled extension, Python 3.9 or newer, Linux,
macOS and FreeBSD (on Windows use [WSL2](../windows/windows-wsl2.md)). From a checkout:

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

## Where next

You now have a station, a client and a test in Python. The reference lists every class, the tutorial builds the same station in config, C and Python, and the C chapter shows what sits under the package.

- \ref core.py "Python API reference"
- [Pumping station tutorial](../tutorial/tutorial-start.md)
- [Embedding elk in C](../library/library-start.md)
- [Windows route](../windows/windows-route.md)
