# WebAssembly build

`make wasm` compiles the library with Emscripten into `build/wasm/mogbus.mjs` + `mogbus.wasm` for
the browser playground. `make wasm-test` (also `make tests WHAT=wasm`, part of `WHAT=all`) runs
`tests/wasm/smoke.c` under Node. Both need `emcc` on `PATH`; without it the wasm test scope is
skipped with a message.

## What is different from the native build

Only the OS layer, as for Windows:

| File | Role in the wasm build |
|---|---|
| [`os_socket_wasm.c`](https://github.com/BolvicBolvicovic/mogbus/blob/main/src/os/os_socket_wasm.c) | sockets and `os_wait()` over an in-instance virtual network (IPv4 only, host names resolve to `127.0.0.1`) |
| [`os_serial_win32.c`](https://github.com/BolvicBolvicovic/mogbus/blob/main/src/os/os_serial_win32.c) | the portable "serial not supported" stub, shared with Windows |
| `os_*_posix.c` | time, mutex, errors and console: Emscripten provides the POSIX calls they use |

TLS is off (`net_tls_stub.c`), the config loader is on. Every `MOGBUS_API` function of
`include/mogbus.h` is exported, plus the `wasm_*` functions of
[`src/wasm/runtime.c`](https://github.com/BolvicBolvicovic/mogbus/blob/main/src/wasm/runtime.c), so
there is no export list to maintain.

## Blocking calls in a single thread

A browser page cannot sleep inside wasm. The page attaches its contexts with `wasm_attach()` and
calls `wasm_step()` from its own loop. When a blocking call (a client request, a probe) waits in
`os_wait()`, the wait runs the runtime's idle callback, which steps the attached contexts: the
server answers and the call returns, as it would with two processes. A blocking call made from
inside a step (a hook or callback) cannot step again and runs into its timeout.
`mogbus_run()`/`mogbus_server_run()` never return in a page; use `wasm_step()` instead.

## Limits

- A fixed table of 128 sockets, 4 KiB buffered per TCP direction, 4 datagrams queued per UDP
  socket; `wasm_reset()` closes every socket after the contexts are destroyed.
- Serial and PTY modes, TLS and real files are unavailable.
