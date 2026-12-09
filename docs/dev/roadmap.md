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

## Naming and config ergonomics

Ideas from [profiles/test.scm](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/test.scm),
applied across config, C and Python so every surface says the same thing:

- `on-read`/`on-write` name the client read and write callbacks on every surface and at both
  granularities. Today the point actions (`(on-read ...)`, `(on-write ...)` in the config) have
  their device-level counterparts in code under different names: the read side of the access hook
  (`elk_device_set_access_hook()`, `Device.set_access_hook()`) and the written hook
  (`elk_device_set_written_hook()`, `Device.set_written_hook()`). Rename the code side to match:
  a device `on-read` hook runs before the table is read and may veto, a device `on-write` hook
  runs after a write was applied — the same timings as the point actions, with the device hook
  seeing the whole requested range once where a point action runs once per overlapping point.
- The access hook keeps its own name for what it alone does: vetoing a client access before it
  applies (pre-read and pre-write), which the config has no equivalent for. Splitting it into the
  three hooks re-specifies the ordering — FC 17 runs the write side first, then the read side —
  across `on-write`, `on-read` and the access hook, and the docs say which hooks a failing one
  skips.
- Per-point programmatic `on_read`/`on_write` callbacks (Python `Device.add_point(...,
  on_read=...)` and the C equivalent, for code-built devices that today switch on addresses
  inside the one device-wide hook) land with the phase C declarative build, where handlers are
  registered as callbacks.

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
- **Binding**: endpoint + device. The per-protocol device address stays on the device, because it
  is one part of the path to the data: the Modbus unit id today, the topic prefix (`/my-device`)
  for MQTT, with the points' per-protocol addresses hanging below it. The device groups them in
  one id struct (one optional member per protocol — `.modbus` unit id, `.mqtt` topic prefix —
  extensible, an unset member meaning the device is not served by that protocol), not loose
  top-level fields, since a device is addressable by several protocols at once; in config, one
  `(id (modbus 5) (mqtt "/my-device"))` form with one key per protocol, replacing the bare
  `(unit-id ...)`. (`(server-id ...)`
  is not addressing — it is the byte FC 17 Report Server ID returns, so it stays device data.)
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
- Faults sit at two levels: value faults and the device `restart` (a power cycle of the device model:
  points, machines and schedules reset) stay on the device; endpoint faults (delay, drop, disconnect,
  corrupt bytes, and the restart of the endpoint itself: connections, listener, socket or line go down
  and come back) apply at the endpoint, for any protocol; `exception` becomes a per-protocol mapping
  (decided with the second protocol, step 5).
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
3. Move faults to the endpoint boundary (see the design rules). Done: delay, drop, disconnect, corrupt and
   restart are decided and applied by the media from `net_obs_t.link` and set with `elk_set_fault()` on an
   endpoint (C and Python), with `(fault ...)` inside `(endpoint ...)` in a config, or over HTTP on
   `/api/endpoint/faults`. The restart now also exists on the endpoint (connections and the listener, socket or
   line go down for `delay-ms`, then open again; devices untouched); the device `restart` stays because it
   resets the device state.
4. Invert the layering to `server -> protocol adapters -> net (links)`. Done: the adapters, the control
   API and the Modbus counter section are in `src/proto`, and `src/net` includes no `proto/`, `modbus/`
   or `device/` (checked by `tools/check_deps.sh`). The `net_` prefix of the functions in `proto_common` and
   `proto_obs` is kept for now.

Phase B, prove it:

5. A minimal second protocol on the same links, for example an MQTT publisher (it also exercises
   outbound links and push). Let it correct the adapter interface before anything is public.
   - The device fault is the protocol-neutral `error` (optional `code`); each adapter maps it to its
     own error. Modbus is done (exception `code`, default 04); the MQTT adapter adds its mapping and a
     row on [the error fault page](../user/config/faults/error.md).
   - Decide then what a broker is (`(mqtt-broker ...)` in
     [profiles/test.scm](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/test.scm)): an
     endpoint kind that serves MQTT to several devices, or a server over several links, with
     bindings mapping topics the way Modbus bindings map unit ids.

After step 5, before phase C:

- Endpoint faults in the [playground](../user/playground.md). Why: the playground sets and clears
  faults only on devices (`setFault`/`clearFault` in `website/playground/js/elk.js` call
  `elk_device_set_fault()`), so the endpoint faults (delay, drop, disconnect, corrupt, restart)
  that a config, C, Python and HTTP can set are out of reach there. Add them to the endpoint cards
  through `elk_endpoint_set_fault()`/`elk_endpoint_clear_fault()` and show their state and counters,
  like the device faults.

Phase C, public API, redesigned once before 1.0. Nothing has shipped, so API and ABI breaks are
free; the cost of churn is that every change is paid again in Python, wasm and the docs:

6. Declarative build as the main path: the user fills one public description (arrays of links,
   endpoints, devices with their points, faults and machines, bindings) and builds the context in
   one call (`elk_build(&desc, &ctx)`). The config loader only fills the description, Python
   fills the same structs and C users may write it as static (even `const`) data, so config, C and
   Python share one path and toolbox parity holds by construction. The description gives every
   table's size up front, so the build reserves the arena once. Declarative is the default on
   every surface — the config lists options, and C and Python declare the same description;
   imperative calls are the fallback for what a static description cannot express or would make
   cumbersome (step 7).
   - References inside the description: by name in what people write (config, Python), resolved to
     indices at build time; C may use indices directly.
   - C options structs are ZII (zero-initialized means nothing set), with defaults macros where a
     transport has non-zero defaults; point addressing and point behaviour (`static`, `ramp`, ...)
     are tagged unions, not a nullable pointer or loose fields per case.
   - The description mirrors the config field for field: everything a config form can express is a
     field of the matching description struct, so a device is one statically defined struct, not a
     sequence of `elk_add_*` calls. The exceptions are handlers, which are registered as callbacks
     where the config writes machine statements. The playground's C example switches to it, so the
     parity is visible where a newcomer looks first.
   - One call fails in many places, so errors name the entry
     (`devices[3].points[7]: address overlaps devices[3].points[2]`).
   - Public structs need no size or version field before 1.0; layouts change freely and the Python
     layout check (`python/tests/layout.c`) covers the larger set of mirrored structs.
7. Imperative as the fallback: runtime changes stay incremental (`elk_add_*`/`elk_remove_*` for
   devices, endpoints, faults, bindings), because a test adds a device, pulls a link or changes a
   fault mid-run without rebuilding the context. They are built on the same tables.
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
  values. A mapping never overrides the signal it exposes: its data type is checked against the
  point's type, it carries the access (`readable`, `writable`, off by default, stated explicitly)
  and conflicting options are an error, not a silent overwrite.
- Functions (device entry points: a Modbus function code, an MQTT path) are declared once with
  per-protocol addresses and per-protocol triggers, like points, so a device can be queried the
  same way over every protocol it serves. A trigger runs machine statements that mutate points and
  must end in one of the defined responses (`(on "01" (set! (coil 1) #t) (reply "69 96"))`, with
  `log` available as a statement); in C, one handler per function dispatches on a tagged payload
  kind instead of one callback per trigger.
- Faults attach to the object they belong to: a point's value fault on the point, the device
  restart on the device, endpoint faults on the endpoint.
- Keep toolbox parity: config, C and Python describe the same model.

### 2. Protocol and transport separation

- Each protocol declares which media it runs on (TCP, UDP, serial, TLS) and reuses the media from
  the precondition; no protocol owns sockets.
- New protocols are added as adapters without touching media, devices or the endpoint facade.
- Later, not designed yet: user-defined protocols (`(define-protocol "my-protocol" ...)` in
  [profiles/test.scm](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/test.scm)) so a
  private protocol can be described in config; protocols land as internal adapters first, and this
  is revisited only once several of them exist.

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
- Scenarios: seeded randomness (`rng_t` already gives the same fault sequence for the same seed,
  seeded today per endpoint with `(seed ...)`), replayable scenario files, and one optional
  top-level seed for the whole run, set at the top of the config file, that every dice stream
  derives from.
- Recording: capture every frame and value change of a run and replay it against a new build.
- CI: a headless runner with exit status and reports, documented for GitHub Actions and GitLab CI.
