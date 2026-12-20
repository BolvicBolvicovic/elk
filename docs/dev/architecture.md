# Architecture

## Data flow

```
 TCP       client ──[TLS] MBAP+PDU──────► proto/tcp_server ─────────┐
 RTU       client ──addr+PDU+CRC────────► proto/rtu_server ─────────┤
 RTU/TCP   client ──addr+PDU+CRC────────► proto/rtu_server ─────────┤
 ASCII     client ──:hex+LRC+CRLF───────► proto/ascii_server ───────┼─► modbus/pdu ──► device/device ──► data tables
 ASCII/TCP client ──:hex+LRC+CRLF───────► proto/ascii_server ───────┤                        ▲
 UDP       client ──MBAP+PDU datagram───► proto/udp_server ─────────┤          device_tick() │ ramps → registers
 RTU/UDP   client ──RTU frame datagram──► proto/rtu_udp_server ─────┤
 ASCII/UDP client ──ASCII frame datagram► proto/ascii_udp_server ───┘
 MQTT      client ──[TLS] MQTT packets──► mqtt/broker_server ──► mqtt/broker_adapter ──► device/watch (subscribers) and
                                                                                         device_client_write_point() (publishes)
                                                  │                              fault_decide_at()
                                                  ▼
     device/fault (delay / drop / error / corrupt / disconnect /
                   restart / sensor-disconnect)

 config file ──► config/config ──► config/config_device ──► device/device
                  (s7 reads text)
```

0. The loader reads each `(endpoint ...)` into an `elk_endpoint_t` (the type `elk_add_endpoint()` takes), and `main` creates one
   `struct api_endpoint_t` per section and runs them all with `elk_run` (one `os_wait` over the fds of every
   live endpoint, `elk_step`); each `(endpoint ...)` picks the transport below; a host can build the options
   itself and skip `config`. An endpoint `id` (`(endpoint "NAME" ...)`) names an endpoint; a device lists its endpoints
   with `(endpoints ...)` (`device_t.endpoints`, `device_serves()`), and an endpoint serves only those devices.
   Unit ids are unique per endpoint, and at most one device of an endpoint has any-unit, which the
   config loader, `elk_device_add_endpoint` and `elk_add_endpoint` check; the RTU/ASCII unit range
   is `transport_unit_ok()` for both paths, and point name/topic uniqueness is `device_add_point()`'s.
1. At start-up, `config` reads the Scheme file with s7, **without evaluating it**, and builds
   `device_t` objects (data tables plus a list of points).
2. `proto/tcp_server` (Modbus TCP MBAP, optionally TLS-wrapped via `net/net_tls`), `proto/rtu_server` (RTU CRC-framed byte stream, on a serial line or over TCP),
   `proto/ascii_server` (ASCII hex/LRC-framed byte stream, on a serial line or over TCP), `proto/udp_server` (one MBAP ADU per UDP datagram), `proto/ascii_udp_server` (one ASCII frame per UDP datagram), or `proto/rtu_udp_server` (one RTU frame per UDP datagram) finds the device by
   unit/address and calls `modbus_handle_pdu`.
2a. Before that, `modbus_handle_request` runs the device's custom faults (`fault_custom_run()`): each
   one that matches the request (function codes, address filter, device or point target) rolls its
   trigger (percent, `every`/`fire` or schedule) and its handler (`fault_custom_fn`, an internal
   callback with a `void* user`) is called with `fired` true or false, in install order, before the
   access hook, point callbacks and actions, so it can change what the request then reads. Broadcasts (NULL
   rng), listen-only devices and gateway devices (forwarded, not processed locally) never decide
   them. They roll before the built-in kinds, and a device without custom faults draws exactly the
   same random numbers as before. A failed handler is only logged at debug level; the request is
   served anyway. The set lives in `device_t.custom_faults` (base set only, never in machine
   overlays) with trigger progress in `fault_runtime_t.custom`. The trigger machinery itself (schedule steps, progress, hash, percent-or-schedule roll) is device-independent and lives in `util/trigger`.
3. The handler calls `device_tick` (ramps compute their value for "now" and write it into the
   tables), then reads or writes the tables. A function code with no built-in handler goes to
   `function_respond` when the device declares it with `(function ...)` (`device_function_t`: a name,
   a Modbus code and cases matched by a per-protocol selector, today the prefix of the request data;
   a host callback answers instead of the cases), otherwise to exception 01.
4. After processing, `fault_decide_at` evaluates every effective fault kind (a percent roll or a schedule step) and the
   transport applies the combined decision (drop, delay, exception, pdu/register/checksum corrupt,
   or disconnect on TCP-like transports). Effective faults are device faults with overlays from the
   machines' active states; the earliest declared machine wins for each kind. A fired
   `sensor-disconnect` replaces successful FC 02/04 reads with exception 04 before sending, and a
   fired `restart` resets the device after the response is built. Schedule timing and limits are in
   [config reference](../user/config/faults/index.md).

## Project layout

```
include/        elk.h, the public C API of the library; elk_client.h, its client calls (`elk_client_*`) with the types and the mailbox they use (`elk_target_t`, `elk_message_t`, `elk_mailbox_*`); `elk.h` keeps only the types it needs itself (`elk_client_t` and `elk_target_t` forward-declared, `elk_client_options_t`, which `elk_remote_t` holds by value); elk_protocols/modbus.h, its Modbus-only calls (`elk_modbus_*`), included by elk.h
examples/       embed_tcp.c (a host program using only elk.h), tutorial/ (pump_station.c, the C tutorial program), python/ (embed.py and a pytest example), interop/ (pymodbus and paho-mqtt interoperability checks)
src/            the program, one folder per module (headers next to their .c files)
  build_config.h  WITH_TLS and WITH_CONFIG compile-time fallbacks shared by sources and tests
  os/           the only code that includes OS headers: sockets, wait, mutex, serial, clocks, console, error classification (POSIX and Windows files)
  util/         arena implementation, clock, random numbers, logging, result names, transport modes, MQTT wire codec (`mqtt_wire`), shared ids and triggers
  device/       data tables, points, ramps, value encoding, faults, machines and actions
  modbus/       Modbus TCP MBAP, RTU CRC/framing, ASCII hex/LRC framing, and PDU handlers
  webui/        the built-in browser page: index.html, style.css and js/ modules, merged, minified and embedded as a byte array at build time
  net/          the media: TCP pool and streams, UDP datagrams, serial lines, outbound TCP, observability; OpenSSL TLS wrapper or no-TLS stub
  proto/        the Modbus servers and framing adapters (MBAP, RTU, ASCII) over the media, the control API and the Modbus counters
  mqtt/         the MQTT publisher (a remote) and the MQTT broker (an endpoint)
  config/       reads the config file, checks it, builds devices
  endpoint/     transport-independent endpoint facade and the config adapter
  client/       the Modbus client (master) and the MQTT client with the mailbox behind elk_client_*
  tui/          the live terminal UI (table or lines) behind elk_set_tui()
  decode/       the frame decoder (captured MBAP/RTU/ASCII frames as text or JSON)
  wasm/         the browser runtime of the playground (`make wasm`)
  api/          the public C API implementation (top layer)
profiles/       ready-made device profiles
tests/          unit tests and integration tests (vtest); tests/fuzz/ has the libFuzzer harnesses (make fuzz-run)
tools/          the repository's scripts: build and CI (`run_tests.sh`, `changes.sh`, `check_*.sh`, `win32_check.sh`, `gen_sbom.sh`, `make_zip.py`, `install_emsdk.sh`), `docs/` (the site generator), `playground/` (editor, completions), `fuzz.py`, `modbus_probe.py`, `serial_pair.py`, `elk_import.py`, `dup_report.py`, `webui_bundle.sh`
third_party/s7  a trimmed copy of the s7 Scheme reader (used only to read the config; modified, see below)
vlib/           git submodule: the vlib toolchain (arena allocator, test framework), unmodified
```

## Modules

| Folder | Files | Responsibility |
|---|---|---|
| `src/os` | `os_socket`, `os_wait`, `os_mutex`, `os_serial`, `os_time`, `os_console`, `os_error` (each with an `os_X_posix.c` and an `os_X_win32.c`) | the only code that includes OS headers: nonblocking TCP/UDP sockets and address text, `os_wait` (event wait over sockets and serial handles: its entry type is the platform's own `struct pollfd`/`WSAPOLLFD`, and the call is `poll()` on POSIX, `WSAPoll` on Windows, joined by `WaitForMultipleObjects` when the table holds COM ports), a recursive mutex with caller-owned storage (`os_mutex`: pthread, `CRITICAL_SECTION`), serial/PTY open and line setup (termios, Windows `DCB`) with the baud table, monotonic and UTC clocks, the SIGINT/SIGTERM stop hook and the stop-flag type, the terminal size and ANSI check (`os_console_terminal`, which also turns on VT processing on Windows), and last-error classification (`os_retry()`, `os_interrupted()`, ...) so no other file reads `errno` |
| `src/util` | `rng`, `log`, `arena_impl`, `swissmap_impl`, `name_map`, `transport`, `mqtt_wire`, `ids`, `trigger`, `health`, `result`, `serial_rts`, and the headers `function_code.h`, `name.h`, `rs485.h`, `step.h` | reproducible dice, logging (stderr by default, or a host sink via `log_set_sink`; level via `log_set_level`), the table of transports, the MQTT packet codec, ids, triggers, health states, result names, the RS-485 RTS timing, and `name_map`, the swissmap from a name to an index that finds a device in its context and a point on its device without allocating |
| `src/device` | `device`, `machine`, `action`, `expr`, `behaviour`, `encode`, `fault`, `watch`, `point_options`, `remote.h` | the device model and compiled machine runtime; `point_options` turns a public `elk_point_t` into a point, for `elk_device_add_point()` and the config loader alike; `watch` reports which points changed between two polls (see "Point watch" below); knows nothing about Modbus framing, TCP or Scheme. `remote.h` is the only thing it knows about remotes: `remote_ops_t`, four callbacks (`write`, `read`, `ok`, `age_ms`) that point actions and machines call through `device_t.remote_ops`, and `remote_dest_t`, where a reply goes (a point or a stable `val_t*` of an action or machine variable). It includes no client |
| `src/modbus` | `mbap`, `pdu`, `rtu`, `ascii`, `bytes.h` | TCP MBAP, RTU CRC/frame codec, ASCII hex/LRC codec and delimiter scan, function codes, exceptions; knows nothing about sockets or Scheme |
| `src/net` | `net_tls`/`net_tls_stub`, `net_tcp_pool`, `net_tcp_stream`/`net_tcp_out`/`net_udp_dgram`/`net_serial_stream`/`net_proto`, `net_udp`, `net_bind`, `net_link`, `net_obs` | the media: TCP sockets, optional TLS (OpenSSL wrapper or no-TLS stub), shared TCP accept/idle/wait-table connection pool, outbound TCP connection, datagram socket, serial line, bind helpers and `net_poll()`, plus observability and the HTTP endpoint (the `/api/` handler and the protocol metrics section are hooks); must not include `proto/`, `modbus/` or `device/` |
| `src/proto` | `tcp_server`, `rtu_server`, `ascii_server` (each joins a framing adapter to a medium), `mbap_adapter`, `rtu_adapter`, `ascii_adapter` (the framings, which know no link), `udp_server`, `rtu_udp_server`, `ascii_udp_server`, `rtu_framer`, `proto_common`, `proto_control`, `proto_obs` | the Modbus protocol adapters (one framing each, on a medium of `src/net`): MBAP, RTU and ASCII framing, shared RTU rx/framing, delayed replies (`pending_response_t`), PDU dispatch with fault decision and observability, gateway forward slots and MBAP replies (`proto_common`), the runtime control API behind `/api/` (`proto_control`), the Modbus counters and request log (`proto_obs`) |
| `src/mqtt` | `publisher` (the adapter of an outbound medium), `broker_adapter` (the adapter of the TCP stream medium: the sessions of an MQTT broker; of `net/` it includes only `net_proto.h` and `net_obs.h`, enforced by `tools/check_deps.sh`), `broker_server` (joins the broker adapter to the stream medium and TLS) | MQTT 3.1.1 on top of the media: the publisher of a device's points to a broker, and the broker side of a connection (see [MQTT broker](#mqtt-broker-mqttbroker_serverc)); the packets themselves are built and parsed by `util/mqtt_wire` |
| `src/webui` | `webui`, `index.html`, `style.css`, `logo.html`, `js/*.js` | the web page served on `/` of the HTTP endpoint (a vanilla-JS client of `/api/`): the markup in `index.html`, the stylesheet and one file per JavaScript module, merged and minified by `tools/webui_bundle.sh` and turned into a C array by a Makefile rule (`sh`, `awk` and `od`, no other tools) in the gitignored `page_data.h` (see [Web UI sources](webui.md)); knows nothing of the other modules |
| `src/config` | `form`, `config_device`, `config_machine`, `config_fault`, `config` | s7 reading, option checking, error messages |
| `src/endpoint` | `endpoint` (with the limits and option defaults, and `util/transport.h` for the table of transports) | transport-independent facade: `endpoint_options_t`/`endpoint_t` (`init/step/stop/close/serve/run`), PTY/serial open and baud auto-detect, TLS validation (`endpoint_check_tls`) |
| `src/tui` | `tui` | the live terminal UI of a context (`elk_set_tui()`): a terminal table redrawn in place (ANSI sequences, size from `os_console_terminal`, log lines kept in a pane below it through a log sink) or snapshot-then-changes text/JSON lines; renders into a buffer so tests can use a fake terminal size; knows only `device`, `util` and `os` |
| `src/decode` | `decode` | the frame decoder behind `elk --decode`, `elk_modbus_decode_frame()` and Python `decode_frame()`: writes the ADU (MBAP, RTU, ASCII) and PDU fields of every supported function code as text or JSON into a caller buffer, with no allocation and no context. One walk feeds a small writer for both formats; framing is detected from the bytes (protocol id and length, CRC, `:` and LRC), the direction by decoding the PDU both ways with the output muted and comparing the structural problems and the refused values each reading finds; knows only the `modbus` codecs, `util` and `os` |
| `src/client` | `client`, `client_link`, `client_framing`, `client_mqtt`, `mailbox` | the Modbus client (master), joined from two blocks that know nothing of each other: `client_link` (a TCP, UDP or serial connection: name resolution, connect, TLS handshake, serial open and RS-485, byte reads and writes, its own wait entry; it includes nothing of `modbus/`) and `client_framing` (MBAP, RTU and ASCII request encoding and reply scanning on plain buffers; it includes nothing of `os/` or `net/`), enforced by `tools/check_deps.sh`; `client.c` is the state machine that joins them: one request/reply exchange, stepwise (`client_begin`/`client_step`/`client_wait_entry`, never blocking) or blocking (`client_request()` is the same state machine driven by a wait), over TCP (optionally TLS through `net_tls`), UDP or a serial line in every framing (MBAP, RTU, ASCII), lazy connect (names are resolved with `os_resolve` at connect time, the first address that connects wins), reconnect after an error, deadlines, byte timeouts and timeout retries; owns its arena and shares nothing with the servers; knows only the `modbus` codecs, `net/net_tls.h`, `util` and `os` |
| `src/api` | `elk.c`, `elk_device_api.c`, `elk_fault_api.c`, `elk_endpoint_api.c`, `elk_remote_api.c`, `elk_build_api.c`, `elk_internal.h`, `remote.c`, `probe.c`, `client_api.c`, `client_mqtt_api.c`, `decode_api.c`, `elk_control_ops.c`, `elk_export.c`, `value_api.c`, `remote.h`, `client_mqtt_api.h` | the public C API behind `include/elk.h` (see [Embedding elk in C](../user/library/library-start.md)): context, stepping and logging (`elk.c`), then one file per object: devices and points, faults, endpoints, remotes and `elk_build()`; they share `elk_internal.h` (the context and endpoint structs, `LOCK()`, `fail()`), `client_api.c` (the public client calls: function code encoding and strict reply checks over `src/client`, `elk_client_*`, including the follow-up of device identification and the typed calls of FC 07, 08, 0B, 0C, 11, 14, 15, 18 and 2B/0D), `remote.c` (the remotes of a context, see "Remotes" below), `decode_api.c` (`elk_modbus_decode_frame`, a thin wrapper of `src/decode` that needs no context and no lock), and `elk_modbus_probe` (the `--health` client: one FC 08 echo over any network transport, built on the `modbus` codecs; a TLS server without required client certificates is probed through a `client_t`); the top layer, nothing includes it; public enums mirror the internal ones, checked with `_Static_assert` |
| `src/main.c` | | command line, `--check` (quiet by default, `=verbose` prints the summary), printing the PTY slave name; a pure client of `elk.h` (it includes nothing else) and linked against the static library, so the binary and an embedding host share one wiring path |

`tools/check_deps.sh` is the single reference for which module may include which (`check_tree()` lists the
allowed includes of every layer, and its self test shows each rule failing). In short, every layer may use `os`
and `util` and `os` includes no other module (only vlib), and the arrows run `endpoint → proto → net`, `proto → modbus → device`,
`endpoint → mqtt → net` (the MQTT adapters include only `net/net_proto.h` and `net/net_obs.h` of `net`), `net → webui`,
`config → device, endpoint`, `client → modbus, net` (`net/net_tls.h` only), `tui → device`, `decode → modbus`, `wasm → device, endpoint`
and `api` at the top over all of them (`main → api`, only through `include/elk.h`). `net` includes none of `proto`, `modbus`, `mqtt`,
`device` and `endpoint`. `config` includes only
`endpoint/endpoint.h` among the endpoint headers, for the transport table (`util/transport.h`) and the array limits and
option defaults shared with `api`. `endpoint.h` includes the `net` headers for the per-transport option structs it embeds, so config sees them
transitively; `tools/check_deps.sh` checks direct includes, and config itself uses nothing from `net`.
A host that builds its options itself can drop `config/`: `WITH_CONFIG=0`
does exactly that (plus s7 and `main.c`); `api` then compiles its config entry points (`elk_load_config`, ...) as stubs that fail with `ELK_ERR_UNSUPPORTED`. `tools/check_deps.sh` enforces that `endpoint/` never includes `config/` and that `main.c` includes only `elk.h`.
`net_tls` wraps OpenSSL and keeps its headers out of other modules; `net_tls_ctx_t` is a
caller-owned struct holding the `SSL_CTX*` plus its own pool of 32 `net_tls_conn_t` sessions
(handshake/want flags and deadline), so there is no process-global TLS state. In a no-TLS build `net_tls_stub.c`
implements the same API without OpenSSL. `net_tcp_pool` owns only listener, accept, idle and
poll-table bookkeeping for the three TCP transports and is the only place that calls the connection hook
(`net_obs_t.conn_fn`, open at accept, close from `net_tcp_pool_close_conn` with a `net_close_reason_t` chosen by the
endpoint's call site; `net_tcp_conn_t.id`/`announced` give the per-endpoint name and the once-only close); per-connection
framing/TLS setup stays in the protocol adapters. `config` rejects `(tls ...)` at load time in no-TLS builds.
`build_config.h` provides the `WITH_TLS` and `WITH_CONFIG` fallbacks for direct compilations. `device` and `modbus`
can be tested alone, and are (see `tests/`).

Headers sit next to their `.c` files.

## Object model

A context owns five kinds of object, each in one table of its arena and reached through a small
function interface:

- **Link** (medium): a TCP listener and its pool, a UDP socket, a serial port, PTY or fd,
  optionally TLS. It moves bytes or datagrams and reports peers; it knows no protocol. Endpoints and
  remotes use the same links (a remote is an outbound link). A link is internal, the byte-moving half
  of an endpoint, and has no public object: the endpoint's options, faults and `elk_remove_endpoint()`
  are how a program controls it.
- **Endpoint**: one link plus one protocol adapter (Modbus MBAP, RTU, ASCII, ...) and its options.
  The eight transports are endpoint presets. C (`elk_endpoint_*`), Python (`Endpoint`), HTTP
  (`/api/endpoint/...`), the config (`(endpoint ...)`, `--endpoint`) and the source
  (`src/endpoint/`) all say endpoint; "server" means the whole that runs every endpoint of a context.
- **Remote**: an outbound connection of the context (a Modbus client target, an MQTT broker).
- **Device**: the simulated model (points, behaviours, machines, actions, value faults). A device
  never references a link or an endpoint.
- **Binding**: endpoint + device, stored as the device's list of endpoint names. The per-protocol
  address of a device stays on the device, in one id struct with one optional member per protocol
  (`.modbus` unit id, `.mqtt` topic prefix; an unset member means that protocol does not serve the
  device); in config, `(id (modbus 5) (mqtt "/my-device"))`. `(server-id ...)` is not addressing: it
  is the byte FC 17 returns. An endpoint with no device assigned is refused. An endpoint
  resolves its devices when it is created, so a binding changed later only affects endpoints created
  afterwards, and `elk_device_remove_endpoint()` refuses a binding an open endpoint still serves.

Rules:

- Objects are named by pointer (devices, endpoints) or by name (remotes). A pointer is invalid once
  its object is removed, and may name a new object after the arena reuses the slot (removed devices
  and remotes wait in a spare list, because the arena frees nothing).
- One step loop and one `os_wait` drive everything, which keeps runs deterministic and leaves room
  for a virtual clock.
- Faults sit at two levels: value faults and the device `restart` (a power cycle of the model) on
  the device; endpoint faults (delay, drop, disconnect, corrupt, and the restart of the endpoint
  itself) on the endpoint, for any protocol. The device fault `error` is protocol-neutral; each
  adapter maps it to its own error (the Modbus exception `code`).
- Declarative first: the options structs (`elk_options_t` and the ones inside it) describe a whole
  context, `elk_build()` builds it, and the config loader and Python fill the same structs, so the
  three surfaces share one path. The imperative calls (`elk_device_add_point()`, `elk_set_fault()`,
  `elk_remove_*`) change a running context. Machines, point actions, function codes and custom
  faults are not fields: they stay config forms, and C and Python register callbacks instead.
- The high-level path (declare, then `elk_run()`) is built on the low-level one, which stays public:
  `elk_step()`, `elk_poll_fds()` and `elk_run()` carry Python asyncio, the wasm runtime
  and hosts with their own event loop.

## Device model

- A `device_t` has four tables (`coil`, `discrete`, `input`, `holding`), each 65536 values.
- Each address stores which *point* defines it (`owner`). `owner == 0` means "not defined",
  which is how unknown addresses become exception 02.
- A `point_t` says where it lives, how it is encoded (`type`, `word-order`, `byte-order`) and its
  behaviour (`POINT_STATIC`, `POINT_RAMP`, `POINT_MODEL` or `POINT_MACHINE`). `encode_bits()` lays
  a raw 64-bit pattern out in 1-4 registers (word order, then a byte swap in every register);
  `encode_value()` goes through it, so every type shares one layout code. Values are `f64` in
  ramps, models and machines, so `u64`/`s64` above 2^53 round there; a config `(static N)`
  integer on a `u64`/`s64` point is kept exactly in `static_raw` (`static_exact`) and used while
  the point is a plain static. `VT_STRING` points own `length` registers and a padded copy of
  their text in the device arena (`point_t.text`, 2*length bytes): `point_apply` rewrites the
  registers from it, so restart restores the configured text, client writes only change the
  table, and `device_get_point`/`device_set_point` (machines) refuse strings, which config
  rejects as machine targets, inputs, state registers and on-write watches.
- `ramp_value()` is a pure function of `(params, start, now)`. No state, so results are
  reproducible and tests need no clock.
- `POINT_MODEL` points (sine, lag, or a static value with noise) and ramps with noise are
  evaluated by `model_value()` in `behaviour.c`, the one place to add a modifier. Sine and the
  noise modifier are stateless (noise is a hash of unit id, point index and the sample slot
  through `rng_t`). A lag keeps `lag_y`/`lag_ms` in its `model_t` and advances by the exact
  discrete solution each `device_tick`; its target point is read from the tables at that
  moment. `device_reset_models()` restarts lags once the device is complete (a target may be
  declared later) and on `device_restart`; it also releases stuck values. `point_is_timed()` is what machines use to refuse
  ramp and model points.
- The degradation modifier is a struct in `model_t` (times in ms since `dev->start_ms`): drift
  and noise growth are added inside `model_value()` before the noise step, and stuck captures the
  final value at its first evaluation from `stuck_after_ms` (state reset by `model_reset()`).
  `fail-after-ms` is not a value: `device_range_failed()` scans the owners of a read range and
  the read handlers in `pdu.c` (`read_bits`, `read_registers`, FC 23 before it writes, the
  user-defined `(registers ...)` action) answer exception 04 after the address check. It uses the
  configured degradation whatever the point's current kind, so client writes and host claims do
  not clear it; only restart does. Because the exception goes through the normal response path it
  is counted like any other exception.
- A client write turns the owning point static (`device_write`) only when it is not machine-owned;
  a write touching a machine-owned point fails all-or-nothing with exception 02. A successful write
  runs matching machine `on-write` handlers in the same request, after the raw values are applied.

## Memory

- No `malloc` or `free` in this code base. Everything lives in vlib arenas (`ARENA_ALLOC`, `ARENA_PUSH_STRUCT`, `ARENA_PUSH_ARRAY`).
- `main` creates two arenas: `app` (devices, lives until exit) and `scratch`
  (the config file text, released right after loading). Each server (`tcp_server_t`, `rtu_server_t`, ...,
  including its TLS session pool) is a caller-owned struct: a stack local in `main`, but a host may use
  static or arena storage. It must not move between init and close.
- A library host gets one arena per `elk_t` context (`src/api`) holding devices and endpoint slots; `elk_destroy` releases it. The context arena owns every endpoint too (no arena per endpoint): a device can be served by several endpoints, so it must outlive them all.
- Request handling uses fixed-size stack buffers. Nothing is allocated per request.
- Exception: the s7 interpreter allocates internally. It exists only while the config is read
  and is freed with `s7_free` (s7 keeps a few hundred bytes of interned strings; that is
  s7's design and harmless for a one-shot read).
- `ARENA_IMPL` is defined in `src/util/arena_impl.c` only (so `libelk` is self-contained). The test runner (`vlib/vtest.c`) defines its own, so the test binary leaves `arena_impl` out.
- `SWISSMAP_IMPL` is defined in `src/util/swissmap_impl.c` only, for the same reason: `vlib/vtest.c` defines its own, so the test binary leaves `swissmap_impl` out.

## Why s7 reads data instead of running code

The config is read with `(read ...)` and walked as data. This keeps the user-facing format
simple, gives precise error messages, and means a config file cannot run arbitrary code.
Restricted `(machine ...)` forms are read by s7 at load time and compiled into flat
expression/statement arrays, including on-write handlers, per-state fault overlays and optional
state-register points; `read_forms()` calls `s7_read` in a C loop (reader errors arrive on a string
error port and become `syntax error: ...` on the line where the failed read began), the reader tags the first pair of each list with its line (`s7_pair_line`) and `form_fail()` prefixes the message with `FILE:LINE:` or `line LINE:` from `form_ctx_t.at` (the innermost form: `FORM_SCOPE()` in each parser, `form_fail_at()` in the readers; `form_fail_line()` for checks across forms), no user config form is evaluated and no Scheme code
runs at all, and request handling never touches s7. The vendored s7 itself cannot run code: it
is trimmed to the reader, the data types, the garbage collector and the printer (no evaluator,
optimizer, built-in procedures or eval/call/load API; every error is uncaught and goes to the error
port).

## The network loops

### Server objects, signals and SIGPIPE

Every transport is a self-contained object with no process-global state, so one process can host
several servers and drive them from its own loop:

- `X_server_init(&s, &options)` sets up the listener/socket/TLS (`ELK_OK`, or `ELK_ERR_LISTEN` if a TCP listener,
  a UDP socket or a TLS context could not be created) and `X_server_close(&s)` releases it (idempotent; devices and the
  RTU/ASCII fd stay the caller's).
- `X_server_step(&s, max_wait_ms)` runs one poll iteration (`-1` = until the server's next deadline,
  at most 1 s; `0` = nonblocking) and returns `STEP_CONTINUE`, `STEP_DONE` (stopped, or the
  RTU/ASCII peer closed the fd) or `STEP_ERROR` (RTU/ASCII poll failure).
- `X_server_stop(&s)` only sets an `os_stop_flag_t` (`volatile sig_atomic_t`), so it is async-signal-safe; the next step
  returns `STEP_DONE`. A signal that interrupts `poll()` makes the step return, so a run loop sees
  the flag at once.
- `X_server_run(&s, &options)` is init + step loop + close for the binary.

`endpoint/endpoint` wraps all eight transport servers behind one `endpoint_t` selected by the transport (a valid link and framing pair): `endpoint_init`
opens the PTY/serial fd for the `*_pty`/`*_device` modes (and auto-detects a real tty's baud),
`endpoint_pty_name` exposes the PTY slave path, `endpoint_close` also closes fds it opened, and
`endpoint_serve`/`endpoint_run` are the step loop (`ELK_ERR_IO` only on a poll error). The `*_fd` modes serve an
fd the host already owns (socketpair, PTY master) and never close it; the config file cannot select them.

The net layer installs no signal handlers. `main.c` calls `elk_stop_on_signals(&g_ctx)`, which
(through `os_console_on_stop`) handles SIGINT/SIGTERM (no `SA_RESTART`, calling `elk_stop`,
which only sets flags, on the running context) and ignores SIGPIPE. Plain socket sends use `MSG_NOSIGNAL`; RTU/ASCII
byte-stream writes go to PTY/serial fds. TLS sessions (endpoint and client) use a custom OpenSSL BIO over
`os_socket_send()`/`os_socket_recv()` instead of the stock socket BIO, whose `write()` would raise SIGPIPE.

### Threading

The public API is thread-safe per context and always on; there is no option. `elk_t` embeds one
recursive `os_mutex_t` and every public function that takes a context, device or endpoint locks it for
its duration (`LOCK()` in `src/api/elk_internal.h`, a `cleanup` attribute guard, so every return path
unlocks). The layers below the API (`endpoint`, `net`, `device`) know nothing about threads except
two waits: `net_poll()` (through `net_obs_t.lock`) and `frame_wait()` of `elk_step()` unlock around `os_wait()` and lock again afterwards, so a host thread can
call `elk_device_*` while an endpoint is idle, and a request is answered with the lock held. The lock
is recursive because hooks and callbacks run inside the step and may call `elk_device_*`.
`elk_run` is a loop of locked single steps, which also gives waiting host
threads a window between requests; `elk_run` frames last at most 10 ms and every frame ticks all
the devices of the context, so a context without an endpoint still simulates them until `elk_stop`. `elk_stop` sets `elk_t.stopped`, which the step that reports `ELK_STOPPED` clears with an atomic exchange (and `elk_run` on return), so a stop ends one run and the context can be stepped again. Stopping must stay async-signal-safe, so `endpoint_stop` takes no
lock: the stop flags (`os_stop_flag_t`) and `net_obs_t.ready` are atomics, and a step waiting in
`os_wait` notices within its timeout (at most 1 s). Not covered: `elk_destroy` and
`elk_remove_endpoint` racing other calls, a client used by two threads, and the process-wide log
settings (the log prefix and the machine parser's error text are `_Thread_local`). An always-on lock
was chosen over an option because an uncontended recursive mutex costs tens of nanoseconds per call
against the I/O of every request, and an option would add API surface and a mode where a second
thread silently corrupts a device. `tests/threads.c` covers it; run it with `-fsanitize=thread`
after touching the locking.

### Logging (`util/log`)

Logging is process-wide. By default INFO and WARN lines go to stderr with a UTC timestamp; the
binary's `--verbose` sets the DEBUG level. A host embedding the stack installs
`log_set_sink(fn, ctx)` to receive each formatted line (no trailing newline, truncated to 1023
bytes, valid only during the call) and chooses `log_set_level(LOG_LEVEL_DEBUG|INFO|WARN|OFF)`;
lines below the level are dropped before formatting. A `NULL` sink restores stderr.

### TCP (`proto/tcp_server.c`)

One thread, one `poll()` call. Listener setup, accept backoff, free-slot lookup, peer formatting
and idle sweeping are shared with the other TCP transports through `net/net_tcp_pool`; TLS
handshake state is queried through `net/net_tls`. Per connection there is one receive buffer and
one send buffer:

- A response with a delay fault is placed in the send buffer with a due time. The poll timeout
  is the nearest due time, so nothing sleeps.
- While a response is pending, the connection reads no further requests (they wait in the
  kernel), so responses stay in order.

### RTU (`proto/rtu_server.c`)

Single-threaded `poll()` on one bidirectional fd (PTY master, existing device, or similar byte
stream). It is an adapter on the serial medium `net/net_serial_stream` (see below) like ASCII, and
shares `proto/rtu_framer` with RTU-over-TCP: the framer owns the rx buffer, frame extraction, gap/t1.5
handling, and PDU dispatch handoff; the adapter feeds it, runs its gap timer from `tick()` and queues
the reply; the medium owns fd polling, EOF/hangup behavior, and delayed response writes. RTU has no MBAP
length field, so frame boundaries are detected by inter-frame silence. When a baud rate is known
(config/CLI or tty) and no explicit `frame-gap-ms` override is set, Modbus t3.5 is derived from baud
for inter-frame boundaries. Optional `strict_t15` enables a best-effort t1.5 intra-frame discard
heuristic in baud-derived auto mode for RTU byte streams. `frame-gap-ms` is an explicit inter-frame
override. With no known baud, `frame-gap-ms` or the 20 ms default is used as a practical approximation.
Optional `char_timing` (needs a baud; config `char-timing`, library `char_timing`) replaces both
the read-boundary heuristics: `rtu_framer_rx_chars()` dates each character of a `read()` chunk
(newest at the read, the others a character time apart, never closer than one to the previous one),
discards a frame on a silence over t1.5 and drops characters until t3.5 of silence, and processes a
frame at t3.5 without deferring incomplete ones; `frame-gap-ms` still overrides t3.5. The medium
paces replies through the poll timeout (`net_serial_t.pace_char_us`/`tx_start_us`, set by the RTU
adapter at init: a reply character j may be written once `(j+1)` character times have passed since
the first attempt) when the handle is not a real tty (`os_serial_baud() == 0`), and `endpoint.c` asks a real `rtu-device` for low latency
(`os_serial_low_latency()`, `ASYNC_LOW_LATENCY` on Linux, false on Windows, so `char-timing` logs a warning there). Precision limits are in
`docs/user/config/endpoint/char-timing.md`.
After a gap, complete valid CRC frames are parsed/handled; bad CRC, unknown unit, and broadcast (unit 0)
produce no response. Delayed fault responses use the same due-time poll pattern as TCP.

### ASCII (`proto/ascii_server.c`)

Single-threaded `poll()` on one bidirectional byte stream (PTY master or existing device). It does
not use `proto/rtu_framer`: `modbus/ascii` owns the hex/LRC codec and a delimiter scanner, and the
server owns the bounded RX buffer, fd polling, EOF/hangup behavior, and delayed response writes.
A frame is complete at `CR LF`, so complete frames are dispatched immediately without RTU timing;
several frames in one `read()` are handled in order. Malformed frames, bad LRC, broadcast, and
unknown units never reach PDU dispatch and produce no response. Fault drop suppresses the response;
delay faults reuse the due-time poll pattern. Serial line settings apply only here.

### ASCII-over-TCP (`proto/ascii_adapter.c` on the TCP stream medium, joined by `proto/ascii_server.c`)

Single-threaded `poll()` TCP listen loop with up to 32 connections. Each connection borrows the
devices, owns a bounded `MODBUS_ASCII_MAX_FRAME` RX buffer and one delayed-response slot, and uses
the same `modbus/ascii` scanner/codec as the serial ASCII server. Framing semantics are identical:
CRLF-delimited frames dispatch immediately, partial frames time out after 1 s, inter-frame
whitespace is skipped, a second colon resynchronizes, and malformed/bad-LRC frames count one FC08
`0x000C` error per device. Broadcast (unit 0) and unknown units are silent. `address` supports IPv4/IPv6
literals and `idle-timeout-ms` closes idle clients. This is an explicit separate transport selected
by `(endpoint (modbus ascii))`; it is not Modbus TCP (MBAP) and does not alter serial ASCII behavior.
Like RTU-over-TCP it is an adapter (`net_proto_t`) on the `net_tcp_stream` medium; the 1 s partial-frame
timeout is the adapter's `deadline`/`tick`, and a disconnect fault is a `close_requested` flag.

### RTU-over-TCP (`proto/rtu_adapter.c` on the TCP stream medium, joined by `proto/rtu_server.c`)

Single-threaded `poll()` TCP listen/server loop, similar to the TCP server, but each connection
carries Modbus RTU frames instead of MBAP. It reuses `proto/rtu_framer` for shared RTU rx/framing,
`modbus/rtu` for CRC/frame codec and t3.5 timing helpers, and the shared PDU/fault dispatch path.
t1.5 discard is not enforced on RTU-over-TCP because TCP read() boundaries do not reflect UART
character timing. This is an explicit separate transport selected by `(endpoint (modbus rtu))`; it does not alter
TCP MBAP behavior or RTU byte-stream behavior.

RTU-over-TCP was the first transport split into a medium and a protocol adapter. `net/net_tcp_stream` (the
medium, on `net_tcp_pool`) owns accept, close, the idle sweep, the wait table, `recv` and sending
the queued reply, and knows no protocol. The adapter is a const `net_proto_t` (`net/net_proto.h`,
no `modbus/` include): `open/close` per connection, `rx_room/feed/eof` for incoming bytes,
`deadline/tick` for timers (the RTU inter-frame gap, a finished gateway forward) driven by the
medium's clock and wait, `busy` (a reply is queued or a request is upstream: nothing new is read,
no idle close), `reply/reply_sent` (the adapter keeps the reply buffer, the medium writes it when
due) and `close_requested` with an optional `close_reason` (disconnect fault, bad header). The
medium owns the connection slots: the neutral `net_conn_t` it hands to every callback carries `state` (the
adapter's own state of that connection, in storage the adapter gave the medium at init), `peer` (text for
logs, NULL on a serial line) and the idle stamp (`net_conn_touch()`), so an adapter never sees the medium's
types. The same adapter therefore runs on the TCP stream and on the serial line (`net/net_serial_stream`,
one permanent connection): `rtu_adapter.c` and `ascii_adapter.c` are one framing each, and the few details
that differ by link (a disconnect fault exists only on TCP; character timing only on a serial line) are
read from `proto_server_options_t.link`. `rtu_server.c` and `ascii_server.c` only join an adapter to the
medium of its link. The `tcp` transport is the MBAP adapter on the TCP medium (`mbap_adapter.c`: rx buffer,
header check, `net_mbap_respond`, gateway forward finish, delay due time; `tcp_server.c` adds TLS).
`tools/check_deps.sh` keeps the adapters from including any medium: of `net/` they include only
`net_proto.h` and `net_obs.h`.

Endpoint faults (`net/net_link.{h,c}`; delay, drop, disconnect, corrupt, restart) belong to the endpoint, not to a
device, and know no protocol: the set lives in `net_obs_t.link` (a percent or a schedule per kind, trigger
progress from `util/trigger`, its own `rng_t` seeded from the endpoint's `seed` so an endpoint fault never shifts
the device fault rolls, per-kind counters behind `elk_endpoint_faults_total`). Each medium decides once per
reply frame, after the adapter built it and the frame hook saw it, and applies the verdict to the bytes
that leave. The stream and serial media decide when a reply is first due, through `proto->reply()`
(`net_link_reply()`, remembered in the neutral head `net_conn_t`: `link_decided` and `link_due_ms`, reset
when the reply completes or the connection closes): a delay moves `due_ms` later, a drop reports the whole
reply sent (`reply_sent`) without writing it, a disconnect closes with `NET_CLOSE_DISCONNECT_FAULT`
(stream only), a corrupt flips one byte of `net_reply_t.buf` in place (hence not const; the adapter owns
the buffer). The datagram medium decides where the adapter's reply comes back (`dgram_send()`) and
corrupts a copy. With no endpoint fault set `net_link_decide()` rolls nothing. `elk_set_fault()` on an endpoint, the config's `(fault ...)` inside `(endpoint ...)` (`config_parse_endpoint_fault()`
reusing `config_parse_fault()` and then restricting the kinds, stored as a `fault_set_t` in `config_endpoint_t`,
handed over as `endpoint_options_t.faults`) and the HTTP control API (`GET /api/endpoint/faults`,
`PUT`/`DELETE /api/endpoint/faults/{kind}` in `proto_control.c`, which share the body parsing, `put_fault()` and
the answers with the device routes) all end in the same validation through `fault_check()`. `proto_control.c`
cannot include `endpoint/`, so it lives in `proto_control_set_endpoint_fault()`/`proto_control_clear_endpoint_fault()`
and `endpoint_set_fault()`/`endpoint_clear_fault()` delegate to them.

The restart takes the endpoint's link down: `net_link_decide()` sets `net_link_t.restart` (`down`, `reopen_at_ms`)
and returns `verdict.restart` (it wins over disconnect), the media answer `NET_LINK_DOWN` and each does what its link
can reopen. The stream medium closes every connection (`NET_CLOSE_RESTART_FAULT`, through the adapter's `close()`, which
cancels gateway forwards) and the listener; the datagram medium calls the adapter's `reset()` (forward table) and closes
the socket; both remember where they were bound (`net_bind_t`) and, at the start of the next step once
`net_link_reopen_due()`, bind it again, retrying every 500 ms while that fails (`net_link_reopen_failed()` counts it,
`GET /api/endpoint/faults` shows it). The serial medium never closes its borrowed fd (a PTY would change its name, a
host fd is the host's): it resets the adapter like a close, and reads and discards input until the down time ends. The
down time reaches the wait through `net_link_down_timeout()`, so nothing sleeps. A device `restart` fault stays what it
was (`decision.restart`, a power cycle of the device); both share `FAULT_RESTART`, told apart by `fault_check()`'s
`endpoint` argument (only an endpoint restart has a `delay_ms`, its down time).

TLS is a medium feature: `net_stream_set_tls()` hands the medium a `net_tls_ctx_t` and the
handshake timeout, each accepted connection then gets a session (`net_stream_conn_t.tls`), and the
medium alone drives the handshake, the handshake deadline, the poll interest from want-read and
want-write, and reads and writes through the session (`conn_recv`/`conn_send` are the only places
that choose TLS or plain). Plaintext OpenSSL already decrypted (`SSL_pending`) is read without
waiting for the socket, but only while the adapter is not `busy`, so a delayed reply or an upstream
request is never overtaken. The stub build keeps working: no session is ever created.

The serial `rtu` and `ascii` modes are adapters on the byte-stream medium `net/net_serial_stream` (one serial
line, PTY or host fd; the adapter's state struct starts with a `net_conn_t`, so it is the same
`net_proto_t` with one permanent connection and no TLS). The medium owns the borrowed fd, the wait
(`net_poll()`), reads into a stack buffer fed to the adapter, the end of input (the line ends once the
adapter is no longer `busy`), the hang-up (the adapter's `close()` drops its queued reply and upstream
request, the line ends), dropping what arrives while a request is upstream, writing the reply when due
and the RS-485 RTS turnaround (`util/serial_rts`): the turnaround's poll deadlines join the wait, and
the adapter hears `reply_sent()` only once RTS is released, which keeps it `busy`. Reply pacing at
the line rate (one character per `pace_char_us`, 0 = off) is a medium option the RTU adapter sets;
character timing and strict t1.5 stay in the adapter and the framer. A step ticks the adapter before
the wait, after it only when no input is waiting (a finished forward is queued promptly) and again
after reading, so a gap never fires under bytes already in the fd (the order of `net_tcp_stream`).

### UDP (`proto/udp_server.c`, `net/net_udp.c`)

`net/net_udp` is the shared datagram layer: one bound nonblocking socket (an IP literal or host name resolved by
`net_bind_addrs`, IPv4 first and the first address that binds wins, as for the TCP listeners, `IPV6_V6ONLY` on IPv6), `recvfrom` with `MSG_TRUNC` so empty
datagrams and datagrams longer than the caller's buffer are consumed and dropped (DEBUG log), `sendto`
the peer, `ip:port` peer text for logs, and a fixed 16-slot table of delayed responses (peer address,
bytes, deadline) with `net_udp_flush_due` and `net_udp_poll_timeout`, so the `delay` fault never blocks
and nothing is allocated; a full table drops the new response with a WARN. It carries no framing, so
the RTU and ASCII servers over UDP reuse it unchanged (`NET_UDP_MAX_DATAGRAM` is the medium's own size limit, checked against each framing's largest frame). It includes no `modbus/` or `proto/proto_common.h` header; the gateway forward slots of the three UDP servers live in `net_forward_table_t` (`proto/proto_common.h`), and the address helper `net_bind_addrs` in `net/net_bind`.

The three UDP modes are protocol adapters on the generic datagram medium `net/net_udp_dgram` (on
`net_udp`), the datagram counterpart of `net_tcp_stream`. The medium owns the single-threaded `poll()`
wait (timeout = earliest delayed response or adapter deadline, at most 1 s), the read burst of up to 32
datagrams per step, the delayed-send flush and the sending of replies, and knows no protocol. The adapter
is a const `net_dgram_proto_t` (`net/net_proto.h`, no `modbus/` include): `datagram` (one datagram from a
peer in, at most one reply out as bytes plus due time, the buffer owned by the adapter), `deadline` and
`tick` (a finished gateway forward produces a reply later; `tick` is called until it returns false before
and after every wait) and `max_datagram` (larger datagrams are dropped and counted as rejected). The
gateway forward table (`net_forward_table_t`) is adapter state.

`proto/udp_server` is the MBAP adapter. One datagram is one complete MBAP ADU:
the protocol id must be 0 and the MBAP length must match the datagram size exactly, otherwise the
datagram is ignored (there is no stream to resynchronize or close). Unit routing, the unknown-unit
exception `0B`, PDU handling and fault decisions go through `net_mbap_respond`, shared with
`tcp_server`; the reply goes to the source address. There is no per-peer state, no idle timeout and no
disconnect fault. Selected by `(endpoint (link udp))`; UDP gives no delivery guarantee and the simulator
never retransmits.

`proto/ascii_udp_server` is the ASCII adapter on the same medium and frames with `src/modbus/ascii.c`: a datagram
is accepted only when `modbus_ascii_scan` reports one complete frame spanning the whole datagram and
`modbus_ascii_decode` accepts it, so there is no buffer, resync or partial-frame timeout. Every other
non-empty datagram up to `NET_UDP_MAX_DATAGRAM` counts one FC08 `0x000C` error on every device (as in
`ascii_adapter`); empty and longer datagrams are dropped by `net_udp` before it sees them. Broadcast
and unknown units are silent, the response is encoded uppercase, a `checksum` corrupt fault damages
only the LRC, and the encoded frame goes through `net_udp_send_at`. Selected by `(endpoint (link udp) (modbus ascii))`.

`proto/rtu_udp_server` is the same loop over `net_udp` with RTU framing (selected by
`(endpoint (link udp) (modbus rtu))`). Each datagram (at most `MODBUS_RTU_MAX_FRAME` bytes; longer ones are
dropped by `net_udp_recv`) must satisfy `modbus_rtu_next_frame` with a frame length equal to the
datagram size; otherwise it is rejected whole and, at 4 bytes or more, counted as an FC 08 `0x000C`
communication error on every device. A valid frame goes through `rtu_framer_handle_frame` (shared
with the byte-stream and RTU-over-TCP framer: CRC check, broadcast handling, unit lookup, faults)
using one scratch `rtu_framer_t` in the server struct; the queued reply is moved into the
`net_udp` pending table (so `delay` never blocks) and sent to the source address. No timing state,
no per-peer state, no disconnect fault.

### Outbound TCP (`net/net_tcp_out.c`)

`net_tcp_out` is the medium for a protocol that connects out to a server (the MQTT publisher, later)
instead of listening: one `net_tcp_out_t` is one outbound connection, caller-owned, with
`init/step/send/close` and no allocation. `net_tcp_out_init` resolves the host once (it may block; the
step never does) and the step connects with a nonblocking `os_connect`, a connect timeout and, after a
failed or lost connection, exponential backoff (`net_tcp_out_options_t`: 500 ms doubling to 30 s by
default; a connection that stayed up `stable_ms` starts the backoff over). The adapter is a const
`net_out_proto_t` (`net/net_proto.h`, no protocol include): `connected` (queue the opening frame),
`feed`, `disconnected`, `deadline`/`tick` (only while up) and `close_requested`. It sends through
`net_tcp_out_send`, one call per frame, into a fixed queue (4096 bytes, 16 frames) in the struct; a frame
that does not fit, or any send while not up, returns false and the adapter decides what that means
(`net_tcp_out_fits()` asks first; the MQTT publisher leaves the change in its watch and polls again once
`net_tcp_out_pending()` is 0). A
partial write is finished on later steps (the wait asks for OUT while the queue is non-empty). The wait
goes through `net_poll()` only, so remotes, wait groups and the context lock work as for the other media.
Bytes are counted with `net_obs_bytes()`, a sent frame goes through `net_frame_trace()` when queued
(a frame the hook drops is not counted).

Endpoint link faults are decided once per frame when it reaches the head of the queue, with the same
`net_link_reply()` as the stream medium: delay holds it (frames behind it wait), drop discards it,
corrupt flips a byte, disconnect closes the connection (the queue is lost, the adapter hears
`disconnected`) and reconnects after the backoff, restart closes it too and stays down for `delay_ms`
(`net_link_reopen_due()`, `net_link_down_timeout()`) before connecting again.

TLS is an option of `net_tcp_out_options_t` (`tls`, a `net_tls_client_config_t`, and `tls_name`, the name the
certificate must carry; both are read by `net_tcp_out_init`, which loads the files into the medium's own
`net_tls_ctx_t`, so a file that does not load fails the init). Once the TCP connect is done the state stays
`NET_OUT_CONNECTING` while the handshake runs (`handshaking`, with a fresh connect timeout), the wait asks for
what OpenSSL wants (`net_tls_conn_poll_events()`), and the adapter hears `connected` only when the handshake is
done, so it never sees an unencrypted frame. A failed handshake closes the connection like a failed connect
(WARN, backoff). Frames, the queue, link faults and byte counters are those of the plaintext stream; the read
loops until the session wants more bytes, since what OpenSSL has decrypted does not wake the socket, and a
write that wants the peer first (`write_wants_read`) does not ask the socket for OUT, which would spin.

### MQTT broker (`mqtt/broker_server.c`)

`mqtt/broker_server.c` joins the broker adapter (`mqtt/broker_adapter.c`) to the TCP stream medium
(`net/net_tcp_stream.c`, which also does TLS), as `proto/tcp_server.c` does for MBAP. An endpoint with
`XPORT_MQTT` (the one TCP + MQTT pair of `util/transport.c`, read as "a client or a remote connects, an
endpoint serves") runs it: `endpoint_t` holds a `mqtt_broker_server_t` in its union and the login in
`endpoint_options_t`, the endpoint facade steps, stops and closes it like any transport, the `endpoint`
layer may include `mqtt` (`tools/check_deps.sh`), and `net_obs_t.section` is the broker's own
metrics section (`mqtt_broker_attach_metrics()`: `elk_mqtt_sessions`, `elk_mqtt_packets_total`,
`elk_mqtt_publishes_total`, `elk_mqtt_writes_total`, `elk_mqtt_suppressed_total`) instead of the Modbus
one; `endpoint_t.modbus` stays as the device list that the HTTP control API reads. The public
`elk_endpoint_t` takes `ELK_FRAMING_MQTT` on a TCP link and `mqtt.username`/`mqtt.password` (a client id,
a retain flag or Modbus options are `ELK_ERR_INVALID`). A broker does not address devices by unit id: a
device bound to one needs an MQTT prefix and no unit id, and the checks for two devices with one unit id
on a shared endpoint (`device_find_unit_conflict()` and `device_find_any_unit_clash()`) take a
`device_endpoint_fn` that leaves the MQTT endpoints out (`endpoint_uses_units()` in `api/`). The adapter is a `net_proto_t` over an array of
`mqtt_session_t`, one per slot of the medium, which the server takes from its own arena at init and
releases at close (`MQTT_BROKER_SESSIONS` = 32, the TLS session limit as well); nothing allocates per
packet. A session holds a 1 KiB receive buffer (a packet that does not fit closes the connection),
a 4 KiB queue of packets to send (of which a client may leave `MQTT_BROKER_CTRL_MAX` = 512 bytes of
control packets unread) and up to 16 topic filters.

- **Sessions.** CONNECT must come first and within `connect_timeout_ms` (10 s). CONNACK 1 is a level
  other than 4, 2 a client id longer than 64 bytes or CleanSession=0 (only clean sessions exist:
  session-present is always 0), 4 a login that differs from the broker's (one user name and
  password, compared in time that depends on their length only; none means anonymous). An empty client
  id is given one (`elk-N`). A client id that connects again closes the older session. The will
  is parsed and ignored. Keep-alive: 1.5 times the client's value of silence closes the connection.
  Anything else a client may not send, a second CONNECT, QoS 2, a malformed packet, a wildcard in a
  PUBLISH topic, closes the connection (`NET_CLOSE_ERROR`).
- **Subscriptions.** SUBSCRIBE keeps valid filters (`mqtt_filter_ok`) and grants QoS 0 whatever was
  asked; an invalid filter or a full table gets 0x80.
- **Writes.** A PUBLISH at the topic of a point (`device_mqtt_find()`) is a client write of one point: the payload
  is read as text of the point's type with `mqtt_payload_parse()` (the same rules as the MQTT client), then
  `device_client_write_check()` says whether a Modbus client write of the value would be accepted
  (`access` read-only or private, discrete and input points, machine-driven points, the point's range), the device's access
  hook may veto it, and `device_client_write_point()`/`_text()` stores it, after which the device's written
  hook and, for a point with a Modbus mapping, `device_actions_on_write()` run (they match by table and
  address). The hooks get a `device_access_t` with `protocol` `ACCESS_MQTT`, the table and address of the
  point (`SPACE_NONE` for a point without a mapping), `function_code` 0 and the words a Modbus write of
  the value would store; `elk_access_t.protocol` carries it to C and Python. MQTT 3.1.1 has no negative
  acknowledgement, so a refused write is acknowledged like any other, counted by result
  (`mqtt_write_result_t`: ok, not_writable, machine, out_of_range, bad_payload, unknown_topic, vetoed) and logged at
  DEBUG. A topic that is no point is dropped, nothing is relayed; the retain flag is ignored; the write
  is shown to every subscriber, its writer included, by the watch, as any change. QoS 1 is answered with
  PUBACK; QoS 2 with PUBREC (the write is applied then, and the id is kept up to `MQTT_BROKER_QOS2` = 8 at a
  time, so a repeated PUBLISH does not write twice) and PUBCOMP to the PUBREL.
  Device faults are decided once per publish, as for a Modbus request: the write is always applied;
  `delay` holds the acknowledgement (up to `MQTT_BROKER_ACKS` per session, queued when due), `error` and
  `drop` suppress it, `corrupt` flips its last byte, `restart` restarts the device after the
  acknowledgement is built.
- **Fan-out.** The broker serves the readable points of its devices that have an MQTT topic under a
  device prefix, on the topic `prefix/topic` (`device_mqtt_path()`: no leading `/` and no
  `address:port` root, because the broker is the root; a filter that starts with `/` matches nothing).
  The adapter owns one watch (`device/watch.h`) and a table of the published points, in two arenas that
  take turns, and builds them again, as the publisher does, when a device or a point was added (every
  session is then owed the current value of what it subscribes to, so nothing pending is lost).
  Each session keeps three bitsets over the table: `subscribed` (recomputed on SUBSCRIBE and
  UNSUBSCRIBE: the only place a filter is matched), `retained_due` and `live_due`.
  `mqtt_broker_server_step()` runs `mqtt_broker_adapter_poll()` first (at most once per millisecond, and the
  step waits at most 100 ms while any session has a filter): the watch callback only sets
  `live_due` bits and always takes the change, so no client can stall the watch or another client. The
  current value of a point is its retained message: a granted SUBSCRIBE owes every point its filter
  matches, sent after the SUBACK with RETAIN=1; changes go with RETAIN=0; a write-only or private point is never
  published. The packet of a due bit is built when the medium asks for the session's next reply
  (`reply()`, only with the queue empty, retained points before changed ones, round robin from the
  last point sent), from `watch_sample()`, so a client that reads slowly gets the latest value of a fast
  point and never a backlog. A publish that waits in the queue is the only packet ahead of the
  PINGRESP and the other control packets of its client.
- **Device faults**, decided once per publish built, with the broker's own `rng_t` (`seed`): `error`,
  `drop` and `sensor-disconnect` suppress it (and its bit is cleared: the next change is published),
  `corrupt` flips the last byte of the frame, `delay` gives the packet a due time, which also holds the
  packets behind it (order is kept) while later changes conflate into it, `restart` sends it and then
  restarts the device. `disconnect` is a fault of the endpoint's link and applies per packet in the
  medium. Frame hooks and traces see every packet in both directions (`net_frame_rx`,
  `net_frame_trace`).
- **Duplex.** MBAP and the other Modbus adapters never read a connection while a reply is
  queued (a request waits for its answer). A broker's output may never run dry, so
  `net_proto_t.duplex` makes the medium also ask for input while a reply is queued
  (`build_poll_table()`, and the TLS path through `conn_handle_tls()`), as long as the adapter
  is not `busy()`; the deadlines of the adapter (keep-alive) are armed then too. The flag is false by
  default, so the other media behave as before (`tests/net_duplex.c`).
- **Packets.** One MQTT packet is one `net_reply_t`, so the link faults of the endpoint (delay,
  drop, corrupt, disconnect) apply per packet.

### Point watch

`device/watch` is what a publisher (the planned MQTT endpoint) uses to publish "on change": nobody asks it for
values, so something has to notice them. `watch_new()` is given the devices an endpoint serves and sizes
everything from them in the arena: per point one slot (offset and width into one `u16` pool) holding the raw
registers last reported, strings by their register length; nothing allocates after that, and a point added
later is not watched by that watch: `watch_covers()` tells a caller that devices or points were added, and
`watch_carry()` copies what the old watch reported into a new one, so only the new points are reported (the MQTT
publisher rebuilds its watch that way, in two arenas of its own that take turns). `watch_poll(w, now_ms, fn, user)` calls `device_tick()` on each device, compares each
point's registers with its slot and calls `fn` with a `watch_event_t` (device, point, and the value as `b`, `i`, `u`,
`f` or `text` by `kind`) for each one that differs, and stores the ones `fn` took. `fn` returns false when it
cannot take a change now (the MQTT publisher's send queue is full): that point stays changed, the poll stops there
and the next poll starts with it, wrapping around the device list, so a caller that takes only part of the changes
per poll still reaches every point in turn. A new watch, or
`watch_mark_all_changed()`, makes the next poll report every point (publish all on connect). Comparing raw registers
makes every type, multi-register values and strings compare alike, and a point rewritten with the same value is no
change. A poll costs O(points) per call plus one `device_tick()` per device; there is no minimum interval, the caller
decides how often to poll.

Sampling is side-effect free in the sense that matters: it does exactly the time update a Modbus read starts with,
and nothing else. `device_tick()` moves ramps, models, clocks and machines to `now_ms` (they are computed at request
time, so without it an idle device would never change), and that is a function of time only, so polling more or
less often gives the same values (a lag uses its exact discrete solution). A poll never calls the access, written,
frame or connection hooks, the point callbacks or actions (`on-read` and `on-write` only run on the client path),
fault decisions or any request counter, and no behaviour advances on a read. Values that host writes, client writes, machines or remote replies
changed are in the tables already, so the next poll reports them and no write path knows the watch. It runs inside an
endpoint step with the context lock held and never locks or blocks.

### Remotes (`api/remote.c`)

A remote is a PLC the context is the master of (user view: `docs/user/config/remote/`). The device
layer cannot include the client, so point actions and machines (`STMT_REMOTE_WRITE`,
`STMT_REMOTE_READ`, `EXPR_REMOTE_OK`, `EXPR_REMOTE_AGE_MS`; remotes are numbered by the order they were
declared in the context) enqueue through `device_t.remote_ops`, which the API sets to the `remote_hub_t` of
its context when a device is created or loaded. `remote_hub_t` holds up to 8 `remote_t`, pushed on
the context arena when declared, each with a client (`client_begin`/`client_step`, so connect, TLS
handshake, send and receive never block), a fixed queue of 16 requests, one request in flight and
the counters. Requests are started from the request path (non-blocking connect and send) and driven
by the frame loop of the context, with or without endpoints: `elk_step()` lets `remote_hub_gather()`
pump the remotes and append the sockets in flight and their deadline to the one wait of the frame, and
pumps them again when it returns, before the endpoints handle their events; `elk_poll_fds()` includes
the same descriptors. A lone endpoint (`endpoint_step()`) does the same from `net_poll()` through
`net_wait_hook_t` on `net_obs_t` (`gather`, `ready`), whose `remotes` also reports the state for
`/metrics` and `GET /api/remotes`.
A reply is delivered by `device_set_point[_host]()` or into the variable on that step, with the
context lock held. Host names are refused (the resolver would block the servers). The config adds
`config_remote.c`; `config_load()` takes the names of the remotes a context already has so
actions compile against them, and statements store the remote index, never a pointer.

### Observability (`net/net_obs.c`)

Each endpoint owns a `net_obs_t` (in `endpoint_t`): counters updated by `net_handle_pdu()` and the
transports, the DEBUG request log line (text, or JSON fields via `log_write_fields`), and the optional
HTTP endpoint. The counters are split in two: `net_obs_t.metrics` (`net_metrics_t`) holds what no
protocol changes (decoded requests, rejected frames, the latency histogram, connections, control
requests), and the protocol section `net_obs_t.section` (an opaque `user` and two render hooks) is how
the protocol on top adds its own counters. The endpoint owns a `net_obs_modbus_t` (`proto/proto_obs.{h,c}`:
requests by function code, outcomes (`net_result_t`), the per-device counters (exceptions by code, faults by
kind) and the borrowed device list) and attaches it with `net_obs_modbus_attach()`. `net_obs_request()` (also in
`proto_obs.c`) classifies the outcome, fills that section, and counts the neutral ones through
`net_obs_count_request()`. `net_obs_render_metrics()` calls the two hooks at the points of the output where those lines
used to be (after `elk_start_time_seconds`, and after the control request counters), so `/metrics` is unchanged. With no section only the neutral
metrics are served. Transports call `net_poll()` instead of `poll()`, which adds the endpoint's sockets to the
same poll set, so the endpoint runs on the endpoint thread with no locking and no allocation.
`net_obs_http_feed()` takes the bytes of one request (head, then a `Content-Length` body of at most
1024 bytes) and builds the response; it is separate from the socket code so `tests/fuzz/fuzz_http.c`
can drive it. With `(http (control on))` the endpoint sets `net_obs_t.control`, and `/api/` requests
go to `net_obs_t.control.handler`, which the endpoint points at `proto_control_handle()` in
`proto/proto_control.c` (`net_obs` keeps the Host and Origin checks, the body limits and the counters, and
answers 404 without a handler): routing, a flat JSON reader and writer, and
the `device_*` calls (including fault changes, validated by `fault_check()` in `device/fault.c`,
which shares its limits with the config loader). The transport rules for faults are the flags `tcp_like`
and `mbap` of the handler's `proto_control_t`, set by `endpoint_init()`.

## Coding rules used here

- Plain C (gnu11), vlib (a git submodule, unmodified here) types (`u8`, `u16`, `f64` ...), vlib macros (`ARRAY_COUNT`, `MIN`, `MAX`,
  `ARENA_*`, `KB`/`MB`).
- No inheritance-style tricks. Polymorphism is a table of `{name, function}` (see
  `DEVICE_ITEMS` in `config_device.c` and `EXPR_FORMS` in `config_machine.c`) or a `switch`.
- Guard clauses and early returns instead of nested `if`.
- A `switch` replaces an `if`/`else if` chain that compares one value against constants. Layout:
  `switch (x)` and `{` on their own lines, `case X:` at the switch's indentation, braces around
  every case body, `} break;` after it even when the body returns, and a `default` on every switch
  (`INVALID_CODE_PATH` from `src/util/log.h` for one that cannot happen; it crashes in every build):

  ```c
  switch (a)
  {
  case A:
  {
  	do_something();
  	redo_something_else();
  } break;
  case B: { do_something(); } break;
  case C: { return error; } break;
  default: { INVALID_CODE_PATH; } break;
  }
  ```
- Enum to name (and name to enum) goes through one designated-initializer table indexed by the
  enum (`static const char* const NAMES[] = { [KIND_A] = "a", ... };`, sized by a `COUNT` member);
  no `switch`-based name functions, no second table for the same enum (`src/util/result.c` and
  `src/util/transport.c` own theirs). No arrays that only list enum values: loop from 0 to the `COUNT`
  member or use the value in place.
- No function that only returns a struct field: callers read the field. Allowed only when the
  struct is forward-declared to the caller (the public `elk_*` accessors of opaque handles).
- Small `static` functions (a few lines) are `static inline`, in headers too.
- A string literal used only in a function is pointed at (`const char*`), never copied into a
  buffer: it lives in the program anyway.
- A map keyed by name or id on a hot path uses `vlib/swissmap.h` (fixed capacity, which fits the
  fixed limits here); a short fixed linear scan stays a loop.
- Imperative, top-to-bottom functions that do the job they need to do; a helper used once is
  usually inlined. `AGENTS.md` has the short list.
- OS calls live only in `src/os/`. Outside it no file may include `<poll.h>`, `<errno.h>`,
  `<signal.h>`, `<unistd.h>`, `<fcntl.h>`, `<termios.h>`, `<pty.h>`, `<netdb.h>`, `<strings.h>` or any
  `<sys/...>`, `<netinet/...>`, `<arpa/...>` header (`tools/check_deps.sh`); ISO C headers
  (`stdio.h`, `string.h`, `stdint.h`, `math.h`, `time.h`, `ctype.h`, ...) are fine, and `net_tls.c`
  may include OpenSSL. Errors are classified with `os_error.h`, not `errno`. One header per module
  (`os_X.h`) with its implementation in `os_X_<platform>.c`; `PLATFORM ?= posix` selects
  `os_*_posix.c`, `PLATFORM=win32` selects `os_*_win32.c` (see [Windows build](#windows-build)).
- No `malloc`/`free` in project code: vlib arenas only, and no allocation per request.
- One result enum: every fallible internal function (client, servers, transports, decoder, probe)
  returns the public `elk_result_t`, so the API passes codes through without converting them;
  `src/util/result.c` holds its only name table (`result_name()`; the public `ELK_RESULTS` of `include/elk.h` lists the codes and builds the enum). A caller switches on the
  codes it handles and leaves the rest to `default`. `ELK_PENDING` (`client/client.h`, not in `elk.h`) is the stepwise "not finished"
  of `client_step()`, never returned by a public call. Outcomes that are not failures keep their own
  enums: `step_t` (`util/step.h`) of an endpoint step; `elk_step()` reports it as `ELK_OK`, `ELK_STOPPED` or `ELK_ERR_IO`, `net_result_t` (what happened to a request, for metrics),
  `net_tls_status_t` (want-read/want-write of a nonblocking session), `expr_failure_t` (why a machine expression stopped, reported as text) and
  `machine_target_status_t` (target lookup while compiling, turned into a config message).
  Helpers with a single failure reason (a listener that cannot open) return `bool` or 0/-1 and
  their caller picks the code.
- One table of transports: the public API names the two halves, a link (`elk_link_t`: TCP, UDP, PTY,
  serial, fd) and a framing (`elk_framing_t`: MBAP, RTU, ASCII, MQTT), and `src/util/transport.c` is the
  only table of the pairs that exist (`transport_t`, `transport_from_pair()`, `transport_link()`,
  `transport_framing()`), with their names and traits (`transport_is()`
  with `TRANSPORT_TCP`, `TRANSPORT_UDP`, `TRANSPORT_SERIAL`, `TRANSPORT_PTY`, `TRANSPORT_FD`, `TRANSPORT_MBAP`, `TRANSPORT_RTU`,
  `TRANSPORT_ASCII`; `TRANSPORT_CONFIG` / `TRANSPORT_CLIENT` are what an endpoint form / a client or remote accepts).
  The config parses `(link NAME)` and `(modbus FRAMING ...)` and looks the pair up with `transport_from_pair()`.
- Public handles are the internal structs: `client_t` is `struct elk_client_t` (the tag is the
  public name), `elk_t` is
  defined in `src/api/elk_internal.h`, so a handle is used as is, without a cast or an accessor, and
  `include/elk.h` stays opaque. Devices and endpoints have no public handle: the API names them (`find_device_named()`, and `find_endpoint_named()`, which takes no lock so `elk_stop()` and the signal handler stay lock-free). Callbacks between layers take the typed object (`remote_ops_t`
  and `net_wait_hook_t` take the `remote_hub_t*`, forward-declared where it is used); `void* user`
  is only for host data of public hooks and for callbacks with several implementers
  (`net_tcp_pool_t`, the log sink).
- Compiled with `-Wall -Wextra -Werror`.
- Doc comments use Doxygen: every source file starts with `/** @file @brief ... */`; a type,
  function or macro gets `/** @brief One sentence. Details. */` above it; members get `/**< ... */`
  after them (or `/** ... */` above); related declarations share a `@name ... @{ ... @}` group.
  Public functions in the public headers (`include/elk.h`, `include/elk_client.h`, `include/elk_protocols/*.h`) document every `@param` and `@return`; internal ones add
  them only when the brief does not already say it. Comments inside function bodies stay `/* */`.
  `make docs` (CI job `docs`) runs Doxygen with warnings as errors, then
  `tools/check_docs.sh briefs`, which fails for any file, struct, union, enum or opaque or
  function-pointer typedef without a brief, then builds the site (see [Documentation site](docs.md)).
- Typedef layout: forward typedefs (`typedef struct x_t x_t;`, enums and unions alike) are grouped
  at the top of the file after the includes; the brief sits directly above the `struct x_t {` or
  `enum x_t {` definition (a brief above the typedef would be attached to the typedef, not the
  type). Never use the combined `typedef struct x_t { ... } x_t;` form, also not in
  `include/elk.h`. Anonymous enums keep their brief directly above them; function-pointer
  typedefs and opaque typedefs keep their own brief above the typedef.

## Build and tests

Robustness evidence beyond the unit tests:

- **Fuzzing:** `tests/fuzz/fuzz_{pdu,mbap,rtu,ascii,mqtt}.c` are libFuzzer harnesses (ASan + UBSan) for the PDU
  handler with a device that has every feature, the MBAP request/response path, RTU codec and stream
  framer (fed in fuzzer-chosen chunks with simulated gaps), ASCII scanning/decoding, and the MQTT
  packet parsers and payload parser (`util/mqtt_wire`). Each checks
  invariants (response sizes, echoed function codes, encode/decode round trips). `make fuzz` builds
  them in `build/fuzz/`, `make fuzz-run FUZZ_SECONDS=N` seeds them with one valid request per FC
  and runs each (`tools/fuzz.py`) for N s, in parallel (at most `FUZZ_JOBS`, default `nproc`); the CI `fuzz` job runs
  30 s each per push, restoring and saving the corpus (`build/fuzz/corpus`) with `actions/cache`, and
  uploads crash reproducers. The longer run happens only at release: the `fuzz` job of
  `.github/workflows/release.yml` runs every harness for 120 s at once (`FUZZ_JOBS` = number of
  harnesses) on the same corpus; a crash does not block `publish` but warns and opens (or comments
  on) a GitHub issue (see [Releases](release.md)); there is no scheduled fuzzing. Replay a reproducer with `build/fuzz/fuzz_NAME FILE`.
- **Malformed and fragmented frames:** `tests/robustness.c` runs every network transport in-process
  through the API: a request sent one byte at a time is answered, and after seeded random garbage
  (biased to frame-start bytes) in random chunks or datagrams, and frames split across datagrams,
  the server still answers a valid request.
- **Load and stability:** `tools/modbus_probe.py load` runs N concurrent TCP clients for a duration and reports
  throughput, latency percentiles, errors and the server's RSS (start, peak, end); it fails on any
  error or memory growth. CI runs 32 clients for 5 s; run it for hours for a soak test. On a laptop
  the Python client tops out near 26 000 req/s against one elk with flat RSS (about 10 MB).
- **Interoperability:** `examples/interop/pymodbus_interop.py` checks every supported FC through
  pymodbus on all six network transports (CI job `interop`), and `examples/interop/mqtt_interop.py` drives the MQTT broker
  endpoint with paho-mqtt (wildcards, retained values, writes at QoS 0, 1 and 2, the login, TLS) and the mosquitto tools,
  in the same job.

`make` builds `elk`; `make lib` builds `libelk.a` and `libelk.so` from the same
objects (compiled `-fPIC -fvisibility=hidden`, so only `ELK_API` symbols are exported), and
`make lib-check` builds `examples/embed_tcp.c` and `examples/tutorial/pump_station.c` against both, runs them and checks the exported symbols.
`make tests` builds both `elk` (used by integration tests)
and `elk-tests`, and `lib-check`, and runs the tests through `tools/run_tests.sh`, which runs each test by
name in its own process (a crash or hang stays in one test) and fails if any one fails. `tests/tcp_server.c` and the other `*_server.c` integration files start the real binary on a private
loopback port and exercise the documented protocol behaviour of each transport (routing, exceptions,
faults, connection limit, malformed frames and datagrams); override the binary with `ELK_BIN`. Tests run in parallel with
`RUN_TESTS_JOBS` workers (default `nproc`) through `xargs -P`, one test per process; integration tests
pick free ports, so no two tests share a resource. The queue is ordered slowest first from the
durations of the previous run (`BIN.times`, or `RUN_TESTS_TIMES`); new tests go first.
`make tests` is a dispatcher over the scopes in `WHAT` (`c`, `python`, `docs`, `webui`, `wasm`, `all`, `auto`): `c` is the run
described above, `python` runs `python-tests` and `python-examples`, `docs` runs `make docs` and
`tools/check_docs.sh examples`, `webui` runs the Node tests of the shared web UI modules (`tests/webui`, see
[the web UI](webui.md)). `auto` (the local default) chooses the scopes from the files changed versus the
merge base with `origin/main` plus uncommitted and untracked files (`tools/changes.sh scope`, which prints its
choice); when the `CI` environment variable is set the default is `c`, and CI jobs for Python and docs keep their
own targets. `SUITES=a,b` limits the `c` scope to those vtest suites (`RUN_TESTS_SUITES` for `run_tests.sh`).
Writing tests (vtest, `vlib/vtest.h`):

- Prefer `ASSERT_EQ(a, b)`: it prints both sides on failure, and the type of `a` picks the comparison (signed or unsigned integers, floating point, `char*` as strings, other pointers by address), so put the computed value first and a literal second. `ASSERT_EQ(a, b, n)` compares `n` bytes and prints the first difference. `ASSERT_EQ(cond)` is a plain `ASSERT`; keep it for compound conditions. The two sides are macro arguments, evaluated in an unspecified order: when one side reads what the other writes (`ASSERT_EQ(fill(buf), strlen(buf))`), store the call in a local first.
- `ASSERT_MSG(cond, fmt, ...)` adds context (the input, the error text) that the failing expression does not show.
- Release what a test acquires with `DEFER(fn, arg)` instead of cleanup code at the end, so a failing assert does not leak sockets, threads or servers into the rest of a whole-suite run. `DEFER` is a declaration bound to its enclosing block: it runs last in, first out when the block exits (end, `return`, `break`, `continue`) while the block's locals are alive, so `arg` may point to them, and on a failing assert all pending cleanups run before the jump. The callbacks in `tests/tests_utils/test_support.h` take the address of the variable and read its current value: `DEFER(ts_defer_destroy, &ctx)` (a `elk_t*`), `ts_defer_server_close`, `ts_defer_client_close`, `ts_defer_arena_release` and `ts_defer_close_fd` (`&fd`, an `int`) release it and reset it to NULL (or -1), so a test that closes early only has to call the helper itself or set the variable back; `ts_defer_server_cleanup` takes a `ts_server_t*` and `ts_defer_unlink` a path buffer. Defer right after acquiring, and do not DEFER one variable twice in a block: both cleanups would see its last value, so close it (`ts_defer_close_fd(&fd)`) before reassigning. A `DEFER` in a loop body or a bare block ends with that iteration or block, and it cannot be the only statement of an unbraced `if`/`for`/`while` nor directly follow a label. At most 32 cleanups are pending at once.
- A test file whose tests all need a context declares it with `TS_CONTEXT_PER_TEST(ts_ctx)`: a `PRE_TEST` makes `ts_ctx` before every test of the file and a `POST_TEST` destroys it after the test and its `DEFER` cleanups, a failing test included. Every test runs in its own process, so nothing is shared between tests. A test that builds a context (`elk_build()`), needs a second one, or tests `elk_create()` itself makes its own with a different name.
- A helper that returns a resource to its caller (a started server, a config file) cannot `DEFER` it: the cleanup would run when the helper returns. The helper registers a test-end cleanup with `vtest_defer(fn, arg, __LINE__)` (`ts_defer_remove(path)` does it for a file), whose `arg` must outlive the helper (a static, arena or heap object, or a value), or the test passes its variable in (`elk_t* ctx = NULL; DEFER(ts_defer_destroy, &ctx); dev = make_device(&ctx);`).
- A table-driven test that includes `tests/tests_utils/test_case.h` sets `test_case` before each row; its `ASSERT` names the row in the failure output. The typed `ASSERT_EQ(a, b)` does not, so inside such a loop use `ASSERT_EQ(cond)` or `ASSERT_MSG(..., "case: %s", test_case)`.
`make asan` builds separate `.asan.o` objects and runs the tests under ASan + UBSan; s7 is
compiled without sanitizers because UBSan reports a misaligned load in its `local_strncmp`.
Compilations emit `.d` dependency files (`-MMD -MP`), so editing a header rebuilds every
object that includes it. CI (`.github/workflows/ci.yml`) starts only for code paths, and its
`changes` job (`tools/changes.sh ci`, sharing one file-to-category table with the `make tests` scope selection) skips the build and test jobs when C files changed only in
comments or only packaging files changed. It runs these checks plus a `WITH_TLS=0` job
with no OpenSSL install step, which also runs `WITH_CONFIG=0` (and `WITH_CONFIG=0 WITH_TLS=0`) tests. The Makefile is based on the one `vlib/gen_makefile.py` creates, but finds
sources recursively because modules have sub-folders. `WITH_TLS=auto` (default) detects OpenSSL
via `pkg-config`; `WITH_TLS=1` requires it and fails early otherwise, while `WITH_TLS=0` compiles
only the no-TLS stub and omits OpenSSL flags/libraries. `WITH_CONFIG=1` (default) or `0`: with `0` the
Makefile skips `src/config/*`, `main.c` and s7, so there is no `elk`
binary, `make` builds the libraries, and `make tests` builds the test binary without the tests that need
the config loader or the binary (`config`, the `*_cli`, `tcp_server`, `*_tcp_server`, `udp_server`, `*_udp_server` and `machine_e2e` test files).
The `elk` binary is `main.o` linked with a static library of the same build variant (`libelk.a` in a prod build, else `libelk.dev.a`, `libelk.notls.asan.a`, ...; `make clean` removes them all), never with the `.so`. Object files are tagged per TLS (`.notls`) and config (`.nocfg`) setting, and `.build-mode` records
both, so switching configurations without a clean rebuild is safe. s7 is compiled with its own relaxed flags
(`-DWITH_SYSTEM_EXTRAS=0 -DWITH_C_LOADER=0`, so even s7's file and OS functions are off).

Release builds are reproducible: `REPRO_FLAGS` (`-ffile-prefix-map`), sorted source discovery,
`ar rcsD` and no embedded timestamps make `elk`, `libelk.a` and `libelk.so` identical across
build directories (`tools/check_reproducible.sh`, CI job `reproducible`). `make dist` packs the prod
build into a deterministic tarball and `tools/gen_sbom.sh` writes the SPDX SBOM; `release.yml` runs
both on tags and attests the results. `elk --version` prints the `elk_version()` string plus the
`git describe` revision, which only `main.o` receives. See [Releases](release.md).
The `Dockerfile` (digest-pinned Debian base, non-root UID 10001, `elk --health` check),
`deploy/docker-compose.yml` and `deploy/kubernetes/elk.yaml` are verified by the `docker` CI job;
see [Run elk in Docker](../user/deployment/docker.md).

The vendored s7 is a trimmed copy of version 10.6 (the notice at the top of `third_party/s7/s7.h`
says what was removed): about 11,000 lines of `s7.c` instead of 96,000. It is maintained here and
is not a drop-in replacement for upstream: taking a newer s7 means redoing the cut, which is
mechanical (keep what `s7_read`, `s7_object_to_string` and the accessors declared in `s7.h` reach).
Change it only to fix a reader or printer problem, and never add back anything that evaluates code.

### Windows build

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
- Release: `make PLATFORM=win32 CROSS= WITH_TLS=1 dist` writes `dist/elk-<version>-windows-x86_64.zip`
  (`tools/make_zip.py`: sorted entries, `SOURCE_DATE_EPOCH` timestamps, fixed modes; PE links use
  `--no-insert-timestamp`), the SBOM (`tools/gen_sbom.sh` reads PE imports with `objdump -p` and lists
  the statically linked OpenSSL as a package) and `SHA256SUMS`; `windows-native` builds it on every run; see [Releases](release.md).

## Roadmap

Outstanding work is listed in [Roadmap](roadmap.md).
