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

## Website

- Line numbers in config errors. Why: the [playground](../user/playground.md) marks C and Python
  errors on their line but a config error only names the key, and `elk --check` has the same
  gap. The s7 reader knows the position of each form; the loader drops it. The reader
  work below makes this item easy: it can keep the position of every form from the start.

## Config reader

- Trim the vendored s7 (`third_party/s7`, about 96,000 lines: a whole Scheme interpreter) down to a
  reader. elk already runs no Scheme code: the loader reads every form with `s7_read` and walks it
  with the list accessors. What remains is removing the execution parts so they stop weighing on the
  binary, `libelk`, the wasm module, the build time, the scan-build exclusion and the SBOM. Keep
  `read` (note that `s7_read` is driven by the evaluator's op loop, so the read ops, the barrier and
  the done ops stay), the data types, the garbage collector, the printer (`s7_object_to_string`),
  the error path a reader error takes (`error_nr` to the error port, which the loader reads) and
  the accessors the loader uses (`s7_car`, `s7_cdr`, `s7_integer`, `s7_symbol_name`, ...). Remove
  the evaluator, the other op codes, `catch`, the macros and every built-in procedure that `read`,
  the printer and the loader do not need. Then add a comment at the top of `s7.h` saying the
  execution-related functions were removed, drop the "never modify" rule for `third_party/s7` from
  `AGENTS.md` (the trimmed copy is maintained here) and the scan-build exclusion if the trimmed
  source analyses cleanly.
  - Check each step with every profile, every config example of the docs
    (`tools/check_docs.sh examples`) and the config tests; the reader's syntax errors (`syntax
    error: ...`) must keep their messages.
  - Optionally, keep the position of every form from the start (see "Line numbers in config errors").

## Long term: industrial simulation and verification framework

Next target once every item above is done. Goal: a C-native framework that simulates industrial
devices and verifies real systems (PLCs, gateways, HMIs, SCADA) against them. It does not compete on
protocol count (as ProtoForge does); it competes on the four points below, in order of priority.
Reference scenario: a system integrator has a real Siemens PLC, a simulated Modbus flow meter, a
simulated OPC UA pressure transmitter and an MQTT energy meter; one test run starts the simulated
devices, connects everything, applies a process scenario, injects a communication failure, checks
the PLC's alarm and recovery, checks that SCADA shows the right status, and writes a reproducible
report.

### Precondition: transports independent of Modbus

The transports used to be Modbus-specific end to end, with the layer order `server -> net -> modbus`, so
transports sat on top of the protocol instead of under it (the adapters have moved to `src/proto`, the bullets below describe the original problem):

- Every server file is one framing times one medium (`tcp`, `rtu`, `ascii`, `rtu-tcp`, `ascii-tcp`,
  `udp`, `rtu-udp`, `ascii-udp`), and `elk_mode_t` enumerates that product. MBAP parsing
  (`net_mbap_respond`), the RTU framer (`src/proto/rtu_framer.c`, t3.5 gaps) and ASCII scanning live inside
  the transports.
- `proto/proto_common.h` includes `modbus/mbap.h` and `modbus/ascii.h`; `pending_response_t` is sized by
  `MODBUS_ASCII_MAX_FRAME`; `net_handle_pdu()` calls the PDU dispatcher and the fault decision;
  `net_find_device()` routes by Modbus unit id.
- `net_obs` counts requests by unit and function code and knows exception codes; the HTTP control
  API addresses Modbus tables (`coil`, `holding`, ...).
- Devices store points by Modbus space and address, so a device model is a Modbus register map.

What already helps: `net_tcp_pool`, `net_udp`, `net_tls`, `net_poll()` and the `os/` layer carry no
protocol logic, and `device_tick`, behaviours, machines, actions and faults are mostly
protocol-neutral.

Target model, four kinds of object owned by the context:

- **Link** (medium): a TCP listener and its pool, a UDP socket, a serial port/PTY/fd, optionally
  TLS. Moves bytes or datagrams and reports peers; knows no protocol. Servers and remotes use the
  same links (a remote is an outbound link).
- **Endpoint**: one link plus one protocol adapter (Modbus MBAP, RTU, ASCII, later others) and its
  options. Today's eight modes become endpoint presets; the config mode names stay as aliases.
  C (`elk_endpoint_*`), Python (`Endpoint`), HTTP (`/api/endpoint/...`), the config (`(endpoint ...)`,
  `--endpoint`) and the source (`src/endpoint/`) all say endpoint, with no alias: "server" means the
  whole that runs every endpoint of a context, not one of them.
- **Device**: the simulated model (points, behaviours, machines, actions, value faults). A device
  never references a link or an endpoint.
- **Binding**: endpoint + device + protocol address (a Modbus unit id and register map today).
  Links, endpoints and devices are many-to-many through bindings, so one device can be served on
  several endpoints and protocols at once. An endpoint with no binding written out (today's
  `(endpoint (mode tcp) (port 502))`) binds every device by unit id.

Design rules:

- Modules, not distributed services: each kind (links, endpoints, devices, points, bindings) lives
  in one table in the context's arena and is reached through a small function interface. One step
  loop and one `os_wait` drive everything, which keeps runs deterministic and leaves room for a
  virtual clock (see simulation time below). Cross-references between objects are `uint32_t` table indices, not
  pointers: no pointer lifetimes, a deterministic order, and a state that serializes for recording
  and replay.
- The context supervises the lifecycle of each endpoint and remote: start, stop, restart and health,
  one at a time, while the others keep running (a test that pulls one link must not stop the rest).
- Faults sit at two levels: value faults stay on the device; endpoint faults (delay, drop, disconnect,
  corrupt bytes, restart) apply at the endpoint, for any protocol; `exception` becomes a per-protocol
  mapping.
- Pull and push: today a device value is computed when a request reads it (`device_tick`). Push
  protocols (MQTT publish, OPC UA subscriptions) need change notification. Decide it before
  freezing the adapter interface: changes are noted without allocation and delivered at step
  boundaries.
- The high-level path (declare, then `elk_run()`) is built on the low-level one, which stays
  public: `elk_step()`, `elk_poll_fds()` and `elk_endpoint_step()` carry Python asyncio, the
  wasm runtime and hosts with their own event loop.

Steps, in three phases. Each step is a series of small PRs that keep the eight modes, every
platform and the tests green.

Phase A, internal only (no public API change):

Progress: `net_proto_t` (`src/net/net_proto.h`) and the TCP medium `net_tcp_stream` (which also
does TLS) exist and carry `rtu-tcp`, `ascii-tcp` and `tcp` (the MBAP adapter); the datagram
medium `net_udp_dgram` (`net_dgram_proto_t`) carries `udp`, `rtu-udp` and `ascii-udp`; the
byte-stream medium `net_serial_stream` (serial line, PTY or fd, with the RS-485 RTS turnaround)
carries `rtu` and `ascii`; the eight adapters and their shared helpers (`proto_common`, `rtu_framer`) now live in `src/proto` (`server -> proto -> net`, checked by `tools/check_deps.sh`). The Modbus-aware control API is in `src/proto` (`proto_control`, reached through the `net_obs_t.control.handler` hook). The Modbus section of `net_obs` is in `src/proto` too (`proto_obs`, attached as `net_obs_t.section`) and `tools/check_deps.sh` now forbids `modbus/` and `device/` in `src/net`. `net_obs` keeps the protocol-neutral counters (connections, frames and bytes by direction, rejected frames); the Modbus tables of the HTTP control API are in `src/proto/proto_control.c`.

1. Split `src/net` into links (TCP listener and pool, UDP, serial/PTY/fd, TLS) that move bytes and
   report peers, and protocol adapters (Modbus TCP/MBAP, RTU, ASCII) that frame bytes and call the
   device.
2. Define the adapter interface: feed bytes or a datagram, get frames out, answer through the link
   with the existing deferred-response path (`pending_response_t` sized by the adapter); timing
   rules such as the RTU inter-frame gap stay inside the adapter but are driven by the link's clock
   and wait.
3. Move faults to the endpoint boundary (see the design rules). Done: delay, drop, disconnect and corrupt
   are decided and applied by the media from `net_obs_t.link` and set with `elk_set_fault()` on an endpoint (C
   and Python), with `(fault ...)` inside `(endpoint ...)` in a config, or over HTTP on `/api/endpoint/faults`.
   Left: moving `restart` (and the per-protocol `exception` mapping) off the device level.
4. Invert the layering to `server -> protocol adapters -> net (links)`. Done: the adapters, the control
   API and the Modbus counter section are in `src/proto`, and `src/net` includes no `proto/`, `modbus/`
   or `device/` (checked by `tools/check_deps.sh`). The `net_` prefix of the functions in `proto_common` and
   `proto_obs` is kept for now.

Phase B, prove it:

5. A minimal second protocol on the same links, for example an MQTT publisher (it also exercises
   outbound links and push). Let it correct the adapter interface before anything is public.

Phase C, public API, redesigned once before 1.0. Nothing has shipped, so API and ABI breaks are
free; the cost of churn is that every change is paid again in Python, wasm and the docs:

6. Declarative build as the main path: the user fills one public description (arrays of links,
   endpoints, devices with their points, faults and machines, bindings) and builds the context in
   one call (`elk_build(&desc, &ctx)`). The config loader only fills the description, Python
   fills the same structs and C users may write it as static (even `const`) data, so config, C and
   Python share one path and toolbox parity holds by construction. The description gives every
   table's size up front, so the build reserves the arena once.
   - References inside the description: by name in what people write (config, Python), resolved to
     indices at build time; C may use indices directly.
   - One call fails in many places, so errors name the entry
     (`devices[3].points[7]: address overlaps devices[3].points[2]`).
   - Public structs need no size or version field before 1.0; layouts change freely and the Python
     layout check (`python/tests/layout.c`) covers the larger set of mirrored structs.
7. Runtime changes stay incremental (`elk_add_*`/`elk_remove_*` for devices, endpoints,
   faults, bindings), because a test adds a device, pulls a link or changes a fault mid-run without
   rebuilding the context. They are the secondary path, built on the same tables.
8. Handles become small values instead of pointers: `{ uint32_t index, gen; }` per kind
   (`elk_device_id`, ...). The index is the entry's position in the description, so the user
   usually knows it already; the generation makes a stale id fail cleanly after a removal. Calls
   take the context and lock it (`elk_device_set_value(ctx, id, ...)`).
9. Links, endpoints and bindings in `include/elk.h`, Python and config; the context supervises
    them. The low-level `elk_step()`/`elk_poll_fds()` stay.

### 1. Protocol-independent device models

- A device defined once as signals (typed values with units and ranges), behaviour, machines and
  faults, with no protocol addresses.
- Per-protocol mappings that expose the same signals: Modbus register map (today's points), OPC UA
  nodes, MQTT topics; one device may be served by several protocols at once, all seeing the same
  values.
- Keep toolbox parity: config, C and Python describe the same model.

### 2. Protocol and transport separation

- Each protocol declares which media it runs on (TCP, UDP, serial, TLS) and reuses the media from
  the precondition; no protocol owns sockets.
- New protocols are added as adapters without touching media, devices or the endpoint facade.

### 3. System-level test execution (main differentiator)

- Test runs against real PLCs, gateways, HMIs and SCADA: a test file lists the simulated devices,
  the real endpoints (remotes generalised beyond Modbus), the steps and the expected results.
- Steps: start devices, wait for connections, apply a process scenario, inject a failure (fault or
  link loss), and assert on what the system under test does (writes it makes, alarms it raises,
  values it reports upstream), with timeouts.
- Reports: a deterministic, machine-readable result (JUnit XML and JSON) plus a readable summary
  with the trace of every step, the same for the same inputs.

### 4. Deterministic simulation and automation

- Simulation time under control: a virtual clock for behaviours, machines, faults and deadlines
  (the wasm runtime's stepped `os_wait` is a starting point), plus real-time mode for real devices.
- Scenarios: seeded randomness (`rng_t` already gives the same fault sequence for the same seed), replayable scenario files.
- Recording: capture every frame and value change of a run and replay it against a new build.
- CI: a headless runner with exit status and reports, documented for GitHub Actions and GitLab CI.
