# What elk does

elk pretends to be an industrial device, so that the things around it (a SCADA screen, a PLC, a gateway,
a data logger, your own test) have something to talk to. This page walks through what you can do with
it, in the order you will probably want to do it: describe a device, make it move, break it on purpose,
reach it over a protocol, watch it and embed it. Each section ends with the page that goes further.

## Describe a device

A device is a list of named *points*: the level of a tank, a switch, a setpoint. You write them in a
small config file, with a type, a start value and the unit and note a person needs, and elk serves
them. A point can be a bit or a 16, 32 or 64-bit integer, a float32 or float64, or a string, with the
word and byte order (ABCD, CDAB, BADC, DCBA) of the real device when a protocol lays values out in
registers. Up to `ELK_MAX_DEVICES` (16) devices live in one context; the devices of an endpoint are told apart by their id.

Clients can write the coil and holding points you do not make `read-only` or `private`; writing a point that moves by itself freezes it at the
written value, which is how a test changes a sensor. A `read-only` point refuses every client
write. A point with a `range` refuses a write outside its limits.

Go further: [Devices and points](explanation/devices-and-points.md), [the config format](config/format.md),
[ready-made profiles](profiles/using-profiles.md) and [importing a register map](import/import-overview.md).

## Make it move

A point has one *behaviour* that decides its value at each moment:

- `static` holds a fixed value.
- `ramp` climbs between two numbers and wraps, bounces or holds.
- `sine` swings around a centre.
- `lag` follows a number or another point the way a heater follows its setpoint.
- `clock` shows a field of the wall-clock time (year, month, day, weekday, hour, minute, second or unix time).

`noise` (uniform or gaussian, reproducible with a seed) and `degradation` (drift, growing noise, a stuck
value, a read failure after some time, healed by a restart) can be added on top. When a value depends
on other values, a *machine* holds the logic: a bounded, scripted state machine that owns some points,
and a point *action* runs statements when a client reads or writes a point.

Go further: [behaviours](config/behaviours/index.md), [machines](config/machines/index.md),
[actions](config/actions/index.md), and [step 3 of the tutorial](tutorial/tutorial-simulate.md).

## Break it on purpose

A real device answers late, answers wrongly or stops answering. A *fault* does the same, one definition
per kind and device: `delay`, `drop`, `error`, `corrupt`, `restart`, `sensor-disconnect` and, on
TCP-like transports, `disconnect`. Each one fires by percent chance or by a schedule of up to eight
steps (`after-ms` and `count`), and a delayed answer never blocks other clients. `error` is protocol
neutral: Modbus answers an exception, MQTT suppresses the publish.

Go further: [Faults](explanation/faults.md) and [the fault reference](config/faults/index.md).

## Reach it over a protocol

elk speaks two protocols today, and the device does not change when you add the second: a device and a
point carry one *id* for each protocol that should reach them.

- **Modbus** is served on TCP (optionally TLS-wrapped), UDP, and RTU or ASCII frames on a PTY, a serial device, a TCP byte stream or UDP datagrams. It answers the standard function codes and takes your own with `(function ...)`; [Modbus support](modbus/modbus-overview.md) has the full list.
- **MQTT** is published to a broker (MQTT 3.1.1, QoS 0, 1 or 2) when a value changes, with an optional retain flag, a user name and a password. elk is the client of the broker, so the broker is a *remote*. An endpoint can also be a broker itself: `(endpoint ... (mqtt))` serves the MQTT points of its devices to subscribers, and a publish to a topic writes the point. The C and Python clients can read and write topics, with TLS.

Go further: [Endpoints and remotes](explanation/endpoints-and-remotes.md), [Transports](transports/transports.md),
[Modbus support](modbus/modbus-overview.md), [MQTT](explanation/mqtt.md) and
[Publish a device to MQTT](mqtt-publish.md).

## Test what sits around the device

`(remote "plc" ...)` makes elk the master of a real PLC. Actions and machines `remote-write`,
`remote-read` and check `remote-ok?` without ever blocking a server, so you see how the PLC behaves when
its master acts on problematic devices.

Go further: [the remote reference](config/remote/index.md).

## Watch it

An optional HTTP endpoint serves `/healthz`, `/readyz` and Prometheus `/metrics`. `--web` adds a web UI
with the live value of every point, `--tui` a terminal view, `-v` a log line for every request and
`--log-format json` one JSON object per log line. `(http (control on))` adds an opt-in JSON API to read
and write points and to set or clear faults while elk runs, and `elk --decode` turns a captured Modbus
frame into a readable breakdown.

Go further: [Health, readiness and metrics](observability/http-endpoint.md), [the web UI](observability/web-ui.md),
[Logs](observability/logs.md), [the control API](observability/api/control-api.md) and
[Decoding frames](modbus/decoding-frames.md).

## Embed it

`libelk.a` and `libelk.so` have a small C API (`include/elk.h`), and a Python package sits on top of it,
for pytest and scripts. Both can describe a whole context as data, serve it from your own loop, move
values from the host side, react to client requests with hooks, and talk back with a client for every
Modbus network transport and serial line and for MQTT brokers, with typed calls, raw requests, timeouts,
retries and reconnects. The `elk` program is itself a client of the C API.

Go further: [Embedding elk in C](library/library-start.md) and [Embedding elk in C and Python](library/library-start.md).

## How it is built

elk is plain C (gnu11) with the [vlib](https://github.com/BolvicBolvicovic/vlib) toolchain. All memory comes
from vlib arenas; the embedded s7 interpreter manages its own memory internally and is only alive
while the config is read.

Linux comes first, and the OS calls live in `src/os`. The binary and the C tests also build and run on macOS and FreeBSD, and so do the library, `make install` and Python ([macOS](building.md#macos), [FreeBSD](building.md#freebsd-and-other-bsds)). On Windows, run elk in [Docker Desktop or WSL2](windows/windows-route.md), or try the experimental [native build](windows/windows-native.md) of the network transports and COM ports.

## Next

New here? The [pumping station tutorial](tutorial/tutorial-start.md) walks through most of what is on
this page, and the [glossary](glossary.md) names the words it uses.
