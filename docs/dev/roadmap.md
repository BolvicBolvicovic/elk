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

## Documentation

Rework the user docs around Diátaxis and one writing voice. Why: pages currently mix modes, so a
reader who wants a working context in five minutes meets architecture, and a reader who wants an
exact signature meets a tutorial.

Four modes, never mixed on one page:

| Mode | Reader's question | Goal | Avoid |
| --- | --- | --- | --- |
| Getting started | "Does this work quickly?" | A first working result in under 5 minutes | Long architecture essays, heavy setup |
| Tutorial | "Show me how to build something." | Learn by doing one complete flow | Skipping steps, dumping API specs |
| How-to | "How do I solve this problem?" | A reliable recipe for the task | Teaching the basics again |
| Reference | "What are the exact parameters?" | Fast lookup and exact truth | Storytelling, tutorial filler |
| Explanation | "Why is it designed this way?" | A mental model | Step-by-step command checklists |

- Getting started: a minimal program that answers one Modbus request, copy-pasteable commands and
  the expected output.
- Tutorials: one small project from scratch (for example a simulated meter served over TCP and read
  with pymodbus), complete and runnable.
- How-to: one page per real task (TLS, a serial PTY, a config-driven simulation, Python asyncio,
  Docker deployment), assuming the basics.
- Reference and explanation: the generated API, config and CLI reference stays exact; the concept
  pages (architecture, transports, faults) keep the design rationale. The two stay separate.
- The home page (`README.md`, the site home in `docs/site.json`) and the Doxygen project brief must
  be realigned with what elk is aiming for: a simulation and verification framework that speaks
  several protocols, not a Modbus device emulator. Today `README.md` opens with "A Modbus device
  simulator." and the Doxygen brief repeats it, which undersells the endpoints, remotes, MQTT side
  and the library.

Writing style, on every page:

- Lead with code, then explain the two or three lines that matter.
- Second person and active verbs: "Create an endpoint", not "An endpoint should be created".
- Show the expected output after a command, and the one failure a reader is likely to hit next to
  the step that causes it.
- Paragraphs of two to four sentences; use tables, bullets and callouts so a page skims well.
- No "simply", "just" or "easily": if a step needs twenty lines, say so.
- No marketing or comparisons on technical pages.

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

### Precondition: transports independent of Modbus

The transports used to be Modbus-specific end to end, with the layer order `server -> net -> modbus`, so
transports sat on top of the protocol instead of under it (the adapters have moved to `src/proto`, the bullets below describe the original problem):

- Every server file is one framing times one medium (`tcp`, `rtu`, `ascii`, `rtu-tcp`, `ascii-tcp`,
  `udp`, `rtu-udp`, `ascii-udp`), and `elk_transport_t` enumerates that product. MBAP parsing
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

Target model, kinds of object owned by the context:

- **Link** (medium): a TCP listener and its pool, a UDP socket, a serial port/PTY/fd, optionally
  TLS. Moves bytes or datagrams and reports peers; knows no protocol. Servers and remotes use the
  same links (a remote is an outbound link). A link is internal, the byte-moving half of an
  endpoint, and has no public object: the endpoint's options, faults and `elk_remove_endpoint()` are
  how a program controls it.
- **Endpoint**: one link plus one protocol adapter (Modbus MBAP, RTU, ASCII, later others) and its
  options. Today's eight transports become endpoint presets; the config transport names stay as aliases.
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
  `(endpoint (transport tcp) (port 502))`) binds every device by unit id.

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
   - Decided: a broker is a *remote*, not an endpoint kind. `(remote "broker" (transport mqtt) ...)` is an
     outbound publisher connection of the context; a device is published under its
     `(id (mqtt "/prefix"))` prefix, each point below it at its `(mqtt "/topic")`
     (`broker-address:port/prefix/topic`), when its value changes. An endpoint that *serves* MQTT
     (subscriptions, writes from the broker side) stays open.

Phase C, public API, redesigned once before 1.0. Nothing has shipped, so API and ABI breaks are
free; the cost of churn is that every change is paid again in Python, wasm and the docs:

6. Declarative build as the main path: the user fills one public options struct (arrays of links,
   endpoints, devices with their points, faults and machines, bindings) and builds the context in
   one call (`elk_build(&ctx, &options)`). The config loader only fills the options, Python fills
   the same structs and C users may write them as static (even `const`) data, so config, C and
   Python share one path and toolbox parity holds by construction. The options give every table's
   size up front, so the build reserves the arena once. Declarative is the default on every
   surface — the config lists options, and C and Python declare the same structs; imperative calls
   are the fallback for what static options cannot express or would make cumbersome (step 7).
   - Progress: `elk_options_t`, `elk_device_options_t` (name, ids, points, endpoint bindings,
     faults, `any_unit`, gateway, function codes, custom faults, file records, FIFOs, CANopen
     objects, identification and status bytes), `elk_endpoint_options_t` with its
     faults and `elk_remote_options_t` exist; `elk_build(&ctx, &options)` builds all of it plus the
     remotes and the endpoints, and names the failing entry by name when it has one
     (`devices[boiler].points[temperature]`, `endpoints[plc]: faults[error]`).
     `examples/embed_tcp.c` builds that way, and Python's `Context.build()` fills the same structs
     through ctypes and calls `elk_build()` (function codes and custom faults are registered right
     after the call, because their callbacks are Python objects). `elk_build()` sizes its arena
     from the description (`device_arena_bytes()`, `endpoint_arena_bytes()`,
     `remote_hub_arena_bytes()`), up to 256 MB, and still chains if a description needs more. The config loader
     fills `elk_remote_options_t` and `elk_endpoint_options_t` (the endpoint section is exactly what
     `elk_endpoint_create()` takes), and its points go through `elk_point_t` and the conversion
     `elk_device_add_point()` uses. The device tables (file records, FIFOs, CANopen objects, identification
     objects, endpoint bindings) already reach the device through the same `device_add_*` calls in the loader and
     in `elk_build()`; the loader only checks the form's syntax first, so its messages keep the line. Clashes between devices (unit id, any-unit, mqtt topic), a point's topic without a
     device prefix and a lag that follows itself are found by device-layer functions
     (`device_find_unit_conflict()`, `device_find_any_unit_clash()`, `device_find_mqtt_clash()`,
     `device_find_topic_without_prefix()`, `device_add_point()`) used by the loader, `elk_build()`,
     `elk_load_config()` and the `elk_device_*` calls. Names (device, point, endpoint id) follow one rule (`name_ok()`), and a lag target that is no point of its device is rejected by `elk_endpoint_create()` as well as by the loader. Both paths create a device with `device_new()` and end in one `device_adopt()`. Links are not fields.
   - Machines and point actions are not fields and are not planned to be: they stay config forms,
     and C and Python get the same effects with callbacks (point callbacks and device hooks). The
     config loader attaches them to the devices it builds.
   - References inside the description: by name in what people write (config, Python), resolved to
     indices at build time; C may use indices directly.
   - C options structs are ZII (zero-initialized means nothing set), with defaults macros where a
     transport has non-zero defaults; point addressing and point behaviour (`static`, `ramp`, ...)
     are tagged unions, not a nullable pointer or loose fields per case.
   - The description mirrors the config field for field: everything a config form can express is a
     field of the matching description struct, so a device is one statically defined struct, not a
     sequence of `elk_add_*` calls. The exceptions are handlers: where a config writes statements
     (function codes, custom faults, machines, point actions), a program registers callbacks.
   - One call fails in many places, so errors name the entry
     (`devices[3].points[7]: address overlaps devices[3].points[2]`).
   - Public structs need no size or version field before 1.0; layouts change freely and the Python
     layout check (`python/tests/layout.c`) covers the larger set of mirrored structs.
7. Imperative as the fallback: runtime changes stay incremental, because a test adds a device,
   pulls a link or changes a fault mid-run without rebuilding the context. They are built on the
   same tables. `elk_remove_endpoint()`, `elk_remove_device()` and `elk_remove_remote()` exist; the
   remove call of a binding is `elk_device_remove_endpoint()`. A removed device and a removed remote wait in
   a spare list and are reused by the next add (`device_reset()`, `remote_take()`), because the arena
   frees nothing; the strings a removed device's points copied stay until `elk_destroy()`.
8. Objects are named by pointers (devices, endpoints) and by name (remotes), decided: a pointer
   becomes invalid when its object is removed, and the docs say so. Bindings are named by the endpoint id; `{ uint32_t index, gen; }` values were the alternative and are not planned.

### 1. Protocol-independent device models

- A device defined once as signals (typed values with units and ranges), behaviour, machines and
  faults, with no protocol addresses. Started: points are named signals with optional per-protocol
  mappings (`(point "NAME" ...)` with `(modbus (holding 0))`, `(mqtt "/topic")`, bare
  `readable`/`writable` flags and `(count N)`; see [point](../user/config/points/point.md)).
  Still missing: units and ranges on a signal.
- Per-protocol mappings that expose the same signals: the Modbus register map and the MQTT topic
  mapping exist (Modbus tables and per-point `(mqtt ...)` below the device's `(id (mqtt "/prefix"))`
  prefix); OPC UA nodes and serving one device over several protocols at once are still open.
  A mapping never overrides the signal it exposes: its data type is checked against the point's
  type, it carries the access (`readable`, `writable`, off by default, stated explicitly) and
  conflicting options are an error, not a silent overwrite.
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
- The client is application-protocol agnostic as well: one `elk_client_*` should read a Modbus
  register, an MQTT topic or whatever another supported protocol exposes, with the protocol taken
  from the client options instead of from the function name. Today the client is Modbus-shaped
  (`elk_client_read_holding_registers()`, `elk_client_write_coils()`, ...) with
  `elk_client_request()` as the generic escape hatch, so check whether it really is agnostic and
  settle a protocol-neutral request/response shape before freezing it.
- Later, not designed yet: user-defined protocols (`(define-protocol "my-protocol" ...)` in
  [profiles/test.scm](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/test.scm)) so a
  private protocol can be described in config; protocols land as internal adapters first, and this
  is revisited only once several of them exist.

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
