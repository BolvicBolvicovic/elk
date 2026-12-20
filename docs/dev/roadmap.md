# Roadmap

Implemented behaviour is documented in [Architecture](architecture.md) and the user docs; only
outstanding work is listed here. When an item is done, document it there and remove it here.

## Protocol validation and compatibility

- Conformance and interoperability runs against commercial PLC/SCADA products, following the method
  of `examples/interop/` (which already checks every FC against pymodbus). Why: supporting an FC does
  not prove interoperability.

## Adoption (gaps compared with pymodbus as a server/simulator)

- Windows (see [Windows build](architecture.md#windows-build) for what exists). Why: many PLC and SCADA engineers
  work on Windows. Remaining:
  - Native COM tests on `windows-latest`: install a com0com pair and run `tests/serial_pair.c` with
    `ELK_TEST_SERIAL_PAIR=COMx,COMy` (today COM ports are tested only under Wine, through a PTY pair).

## Maintainability: repeated code and concepts

The code base only grows, so every new option or transport costs more places to change. A scan (`tools/dup_report.py`, which compares lines by shape so a copy with other names still matches) finds
1.5k repeated lines in `src/` (48k lines) and 1.6k in `tests/` (43k lines), and the list below names the repeated *concepts*, which the line scan cannot see. Ordered by what they save against what they risk; each is one PR, with the tests that exist already as the safety net.

1. **Public and internal twins**: `endpoint_options_t` and `elk_endpoint_t` (110 lines of `options_to_public()` and `options_from_public()` in `api/elk_endpoint_api.c`) and `point_t` and `elk_point_t`. The client twin is gone; these differ in meaningful fields (internal pointers, copied strings), so a merge would add conditionals rather than remove code. Only worth doing together with a change that touches both.
2. **Python client methods**: `AsyncClient` repeats the 30 methods of `Client` with their docstrings (665 lines); the docs check needs the docstrings, so only a generator that writes them could shrink it.
3. **Tests**: every server suite has its own `server_start()` and `client_open()` over the same `ts_` helpers (eight of each); the longest repeated runs are in `rtu_udp_server.c`, `rtu_server.c`, `ascii.c`, `pdu.c`, `fault_custom.c` and `api.c`, mostly cases that differ in a constant and fit a table.

Run `tools/dup_report.py` before and after each of these, and when a feature adds a second copy of something.

## Long term: industrial simulation and verification framework

Next target once every item above is done. Goal: a C-native framework that simulates industrial
devices and verifies real systems (PLCs, gateways, HMIs, SCADA) against them. It does not compete on
protocol count (as ProtoForge does); it competes on the four points below. System-level test
execution is deliberately last, because it needs the deterministic time of step 3 to be usable.
Reference scenario: a system integrator has a real Siemens PLC, a simulated Modbus flow meter, a
simulated OPC UA pressure transmitter and an MQTT energy meter; one test run starts the simulated
devices, connects everything, applies a process scenario, injects a communication failure, checks
the PLC's alarm and recovery, checks that SCADA shows the right status, and writes a reproducible
report.

### 1. Protocol-independent device models

- The MQTT broker endpoint serves a device next to Modbus; still open for it: relaying publishes between
  clients (with retained storage and wills for topics that are no point), persistent sessions, QoS 1 and 2
  towards the client, `$SYS` topics and WebSocket.
- Later, not before the second serving protocol is designed: OPC UA nodes as a mapping (a node id
  and browse name per point). It needs units and ranges first (an OPC UA analog item carries both)
  and a protocol that is not Modbus-shaped, so it comes after them.
- Functions reach only Modbus today. Open: an address and selector for each further protocol, such as an
  MQTT path below the device's prefix. The response forms (`reply`, `echo`, `registers`, `exception`,
  `no-response`) build Modbus PDUs, so a protocol with another reply shape, such as an MQTT payload or an
  OPC UA result, needs its own response form or a protocol-neutral one. Decide that when the second
  protocol is designed.
- Keep toolbox parity: config, C and Python describe the same model.

### 2. Protocol and transport separation

- Supervision: reconnecting one remote without removing it (`elk_remove_remote()` is the only way
  today), with the `elk_restart_options_t` that `elk_endpoint_restart()` takes.
- The client is not yet fully application-protocol agnostic: the other Modbus function codes are kinds of
  the Modbus-shaped `elk_modbus_request()`. Settle a protocol-neutral request/response shape before
  freezing it.
- Later, not designed yet: user-defined protocols (`(define-protocol "my-protocol" ...)`, sketched in
  [config-scratch.scm](https://github.com/BolvicBolvicovic/elk/blob/main/docs/dev/config-scratch.scm)) so a
  private protocol can be described in config; protocols land as internal adapters first, and this
  is revisited only once several of them exist. Each protocol declares which media it runs on and new
  protocols are added as adapters without touching media, devices or the endpoint facade.

### 3. Deterministic simulation and automation

- Simulation time under control: a virtual clock for behaviours, machines, faults and deadlines
  (the wasm runtime's stepped `os_wait` is a starting point), plus real-time mode for real devices.
- Scenarios: seeded randomness (`rng_t` already gives the same fault sequence for the same seed,
  seeded today per endpoint with `(seed ...)`), replayable scenario files, and one optional
  top-level seed for the whole run, set at the top of the config file, that every dice stream
  derives from.
- Recording: capture every frame and value change of a run and replay it against a new build.
- CI: a headless runner with exit status and reports, documented for GitHub Actions and GitLab CI.

### 4. System-level test execution (main differentiator; last item)

- Likely built on [Robot Framework](https://robotframework.org): elk ships Robot libraries for the
  simulated devices and for the real system under test, so a test file lists the simulated devices,
  the real endpoints (remotes generalised beyond Modbus), the steps and the expected results in
  Robot's keyword syntax instead of in a bespoke runner.
- It comes last because it depends on step 3: Robot's sleeps, timeouts and keyword scheduling have
  to run on simulation time, or a process scenario takes real minutes and a run stops being
  reproducible. The integration is therefore attempted only once the virtual clock covers
  behaviours, machines, faults and deadlines; until then an elk process or a Python harness driving
  the existing API is the test path.
- Steps: start devices, wait for connections, apply a process scenario, inject a failure (fault or
  link loss), and assert on what the system under test does (writes it makes, alarms it raises,
  values it reports upstream), with timeouts.
- Reports: Robot emits JUnit XML itself; add a JSON trace of every step and value change so two runs
  with the same inputs compare equal and a report is readable without the Robot log.
