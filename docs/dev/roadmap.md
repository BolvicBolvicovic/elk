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
  - COM ports: a COM-port wait of its own (`os_wait` is now a bare `poll`/`WSAPoll` over sockets, so
    this needs a separate wrapper again: overlapped COM I/O plus `WaitForMultipleObjects`, comm events) and `DCB`/`COMMTIMEOUTS` setup in `os_serial_win32.c`; there is no PTY on Windows, so
    tests would use a com0com pair.
  - Native COM tests with com0com on `windows-latest` (needs the COM-port wait above).
  - OpenSSL (or Schannel) for TLS.
- Transparent gateway: a device whose tables are served by a real remote Modbus device for every
  function code, without a statement per point (remotes forward single coils and registers from
  actions and machines only). Why: pymodbus has `RemoteDeviceContext` for TCP-to-serial gateways.

## Platforms and integration (gaps compared with libmodbus)

- RS-485 line control: `TIOCSRS485` and manual RTS toggling with a delay. Why: half-duplex
  adapters need it, and libmodbus has `modbus_rtu_set_serial_mode` and RTS callbacks.
- macOS and the BSDs. Why: libmodbus builds there natively. Needs a vlib arena backend check and
  `os_serial`/PTY differences.

## Website

- An interactive sandbox on the project website: edit a config, run it, and talk to it with a client
  in the browser. Why: trying mogbus without installing anything lowers the barrier for new users.
  The WebAssembly library and its virtual in-page network are done (see [WebAssembly sandbox](wasm.md));
  what remains is the editor, the client UI and wiring them into `website/index.html`.
