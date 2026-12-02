# WebAssembly sandbox

`make wasm` compiles the library with Emscripten, so a web page can run a Scheme config and talk
Modbus to it entirely inside one wasm instance. There are no OS sockets: `src/os/os_socket_wasm.c`
implements the socket API over a fixed in-instance virtual network, and `os_wait` is a
nonblocking readiness scan. This page describes that layer; the [roadmap](roadmap.md) tracks the
website UI that embeds it.

```bash
make wasm          # build/wasm/mogbus.mjs (+ mogbus.wasm)
make wasm-test     # Node smoke test: config, server, MBAP request/reply
```

## Why the OS layer was enough

The transports, the config loader and the client already talk only to `src/os`. A new platform is
therefore a set of `os_*_wasm.c` files, plus a small page-facing C surface in `src/wasm/sandbox.c`.
No transport, device or Modbus code is conditional on the platform.

| File | What it does |
|---|---|
| `os_socket_wasm.c` | 128-entry virtual socket table: TCP listener/connection pairs with a 4 KiB ring per direction, UDP sockets with an 8-datagram queue, IPv4 addresses in `os_addr_t.raw`, `os_resolve` mapping every valid host name to `127.0.0.1` |
| `os_wait_wasm.c` | reports readiness now; the timeout is ignored because a browser cannot block inside wasm |
| `os_time_wasm.c` | `emscripten_get_now()` for the monotonic clocks, libc for wall time |
| `os_mutex_wasm.c` | a recursion counter: the instance is single-threaded, but the context lock keeps its always-on recursive semantics |
| `os_console_wasm.c` | no signals, no terminal |
| `os_serial_wasm.c` | serial and PTY openers fail with `ENOSYS`; `*_fd` server modes still receive a host handle and are not selected by config |
| `os_error_wasm.c` | `errno` classification used by the virtual network |

`os_net_wasm.h` is the page-facing half of the virtual network: `wasm_net_connect()`,
`wasm_net_send()`/`recv()`/`readable()`/`close()`, UDP open/send/recv and `wasm_net_reset()`. A
page-side connection behaves like an external Modbus master, so a browser client and a library
server exchange real ADUs without a socket or a second thread.

## C surface exported to JavaScript

`src/wasm/sandbox.c` is a flat wrapper over the public API and the virtual network. It is the only
file the wasm module needs beyond the library. The exports are:

- context: `mb_create`, `mb_destroy`, `mb_last_error`, `mb_load_config` (config **text**),
  `mb_step`, `mb_stop`, `mb_now_ms`, `mb_version`;
- servers: `mb_server_count`, `mb_server_start`, `mb_server_start_all`;
- devices: `mb_add_device`, `mb_device_add_forms`, `mb_device_set_value`,
  `mb_device_get_value`;
- scratch: `mb_buffer`, `mb_buffer_size` (one 64 KiB buffer for text in and bytes out);
- virtual network: `mb_net_*` mirroring `os_net_wasm.h`, plus `mb_net_reset`.

`mogbus_load_config_text()` is the C API behind `mb_load_config`: it feeds Scheme text that the
page keeps in an editor buffer, instead of a file path. It is also available as
`Context.load_config_text()` in Python. The text is read as data by the same loader, so a config
works unchanged in a file, a string or the page.

## Driving it from a page

The page owns the clock. Load a config, start the config's servers, then call `mb_step(ctx, 0)`
from `requestAnimationFrame` (or a short `setTimeout`); `0` never blocks. Conversations that need
both sides to advance, such as a remote inside a config, make progress on later steps.

```js
import createMogbusModule from './mogbus.mjs';

const mod = await createMogbusModule();
const ctx = mod._mb_create();
const text = cstr(editor.value);        // malloc + stringToUTF8 + NUL
try {
    if (mod._mb_load_config(ctx, text) !== 0)
        throw new Error(mod.UTF8ToString(mod._mb_last_error(ctx)));
} finally {
    mod._free(text);
}
mod._mb_server_start_all(ctx);

function tick() {
    mod._mb_step(ctx, 0);               // 0 never blocks
    requestAnimationFrame(tick);
}
tick();
```

`cstr` is three lines over `mod._malloc`, `mod.stringToUTF8` and `mod.lengthBytesUTF8`. Free the
strings and handles the page allocates; `mb_destroy(ctx)` releases the context and its servers.

To emulate a Modbus client, connect with `mb_net_connect(cstr('127.0.0.1'), 1502)`, write an ADU
into `mb_buffer()` and `mb_net_send()` it, then step until `mb_net_readable()` and read the reply.
The Node smoke test (`tools/wasm_smoke.mjs`) is a complete example: a TCP request, a remote behind
a second server (both sides advance over several steps), and a UDP datagram exchange.

## Limits and build settings

- TLS is off (`WITH_TLS=0`; the build uses `net_tls_stub.c`). Serial, PTYs and real files are not
  available. The config loader is on (`WITH_CONFIG=1`), including s7.
- The network is virtual and loopback-only: a listener on `0.0.0.0` is reachable from the page,
  but nothing leaves the instance. `os_resolve` accepts any valid host name and returns
  `127.0.0.1`, so configs written for a network work unchanged.
- One 1 MiB stack, 32 MiB initial linear memory with growth, and a fixed socket table: a page
  should use `mb_net_reset()` when it tears down a sandbox.
- `mb_step(ctx, -1)`/`mogbus_run()` would spin, because `os_wait` cannot sleep; always drive the
  context with `0` from the page loop. A future worker could use Emscripten's async APIs instead.

## See also

- [Build from source](../user/building.md#webassembly-sandbox)
- [Architecture](architecture.md)
- [Roadmap](roadmap.md)
