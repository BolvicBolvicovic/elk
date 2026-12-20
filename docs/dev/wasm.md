# WebAssembly build

`make wasm` compiles the library with Emscripten into `build/wasm/elk.mjs` + `elk.wasm` for
the browser playground. `make wasm-test` (also `make tests WHAT=wasm`, part of `WHAT=all`) runs
`tests/wasm/smoke.c` under Node. Both need `emcc` on `PATH`; without it the wasm test scope is
skipped with a message.

## What is different from the native build

Only the OS layer, as for Windows:

| File | Role in the wasm build |
|---|---|
| [`os_socket_wasm.c`](https://github.com/BolvicBolvicovic/elk/blob/main/src/os/os_socket_wasm.c) | sockets and `os_wait()` over an in-instance virtual network (IPv4 only, host names resolve to `127.0.0.1`) |
| [`os_serial_wasm.c`](https://github.com/BolvicBolvicovic/elk/blob/main/src/os/os_serial_wasm.c) | the "serial not supported" stub (no serial port, PTY or `*_fd` mode) |
| `os_*_posix.c` | time, mutex, errors and console: Emscripten provides the POSIX calls they use |

TLS is off (`net_tls_stub.c`), the config loader is on. Every `ELK_API` function of
`include/elk.h` is exported, plus the `wasm_*` functions of
[`src/wasm/runtime.c`](https://github.com/BolvicBolvicovic/elk/blob/main/src/wasm/runtime.c), so
there is no export list to maintain.

## C nodes of the playground

`make playground` also builds the in-page C compiler: it downloads xcc at the `XCC_COMMIT` pinned in
the Makefile, applies [`tools/playground/xcc.patch`](https://github.com/BolvicBolvicovic/elk/blob/main/tools/playground/xcc.patch),
builds the native `wcc` and with it `cc.wasm` (xcc compiled by itself, a WASI program). The patch
adds three linker options: `--import-env` (import `env.memory` and `env.__indirect_function_table`),
`--global-base` and `--table-base`. With them, `website/playground/js/c.js` mallocs a region in the
library's memory, grows its function table, compiles the node for that region and table range, and
instantiates it with the library's memory, table and exports as `env`. The node calls the library
directly and the library calls the node's hooks through the shared table. The library is linked
with `-sALLOW_TABLE_GROWTH=1`, exports `wasmMemory`/`wasmTable`, and exports the libc functions of
`WASM_LIBC` for the nodes. [`tools/playground/headers.py`](https://github.com/BolvicBolvicovic/elk/blob/main/tools/playground/headers.py)
bundles xcc's libc headers and `include/elk.h` into `c-headers.json`, the compiler's
in-memory `/usr/include`. xcc asserts on a compound literal of `elk_value_t` (so the `ELK_BOOL()`,
`ELK_U16()`, ..., `ELK_F64()` and `ELK_TEXT()` macros do not compile in a C node): a node declares
the struct (`elk_value_t v = { .type = ELK_TYPE_F64, .value.as_f64 = 6 };`) and passes `&v`.

## Python nodes of the playground

`make playground` also builds `libelk.so`, the library as an Emscripten side module, linked
from the same objects as `elk.mjs` and the smoke test, and copies
`python/elk/*.py` next to the page. There is one object set in `build/wasm/`, compiled with
`WASM_EH_FLAGS` (`-fPIC -fwasm-exceptions -sSUPPORT_LONGJMP=wasm`, Pyodide's flavour) and linked
with the same flags, so the page needs wasm exception handling (every current browser, Node).
`website/playground/js/python.js` loads Pyodide (version
`PYODIDE_VERSION` there; the Makefile reads it to install the same one from npm for the runtime
test), writes the package and the side module into its file system and imports `elk` with
`ELK_LIB` pointing at it. The side module must be built by the Emscripten Pyodide was built
with: CI pins it in
[`tools/install_emsdk.sh`](https://github.com/BolvicBolvicovic/elk/blob/main/tools/install_emsdk.sh);
bump both together. A run with a Python node then uses Pyodide's instance for everything: the JS
`Elk` class takes the side module's exports from Pyodide's dynamic linker, C nodes link into
Pyodide's memory and table, and the context is created by Python.

## Editor of the playground

The editor is CodeMirror 6, bundled by esbuild from the versions locked in
[`tools/playground/package.json`](https://github.com/BolvicBolvicovic/elk/blob/main/tools/playground/package.json)
into `codemirror.js` (the entry `tools/playground/editor.js` re-exports only what the page uses).
[`tools/playground/completions.py`](https://github.com/BolvicBolvicovic/elk/blob/main/tools/playground/completions.py)
writes `completions.json` from the single sources: the declarations and briefs of
`include/elk.h`, the public API of `python/elk/core.py` (with return annotations, so the
page can follow `dev = ctx.add_device()`), and the config reference entries of `docs/site.json`
(title, summary, syntax, Valid in, and the rows of their Behaviour tables). A new function, method
or config key therefore completes once it is documented. `tests/wasm/editor.mjs` checks the
completion sources in Node.
User names come from the code itself: C and Python walk the Lezer tree (`syntaxTree`, exported by
the bundle) up from the cursor to collect the declarations of each enclosing scope; Scheme has no
tree (a `StreamLanguage`), so its scanner tracks the enclosing forms and reads the `(var ...)`,
`(param ...)` and `(state ...)` of the machine or action around the cursor.

The same `completions.json` feeds two more helps, both pure functions of the editor state that
`tests/wasm/editor.mjs` checks in Node. Signature help (`signatureAt()`): `callAt()` scans the
text before the cursor for the innermost open call (skipping strings, comments and nested
brackets), and the C `params` of the entry, or the Python signature of the method of the receiver's
class (found like completion does), give the parameters; a keyword argument in Python selects its
parameter. The tooltip is a CodeMirror `showTooltip` field built with `textContent` only. Docs jump
(`docUrlAt()`): the Scheme key under the cursor, the entry whose `parents` include the enclosing
form, and its `url`.

The keyboard shortcuts are one table, `website/playground/js/shortcuts.js`: the overlay lists it, and the
keymaps read their keys from it (`cmKey()` for the editor's, `matches()` for the page's), so a
shortcut is added there once. `tests/wasm/editor.mjs` checks that the editor binds every
CodeMirror key the table names.

## Blocking calls in a single thread

A browser page cannot sleep inside wasm. The page attaches its contexts with `wasm_attach()` and
calls `wasm_step()` from its own loop. When a blocking call (a client request, a probe) waits in
`os_wait()`, the wait runs the runtime's idle callback, which steps the attached contexts: the
server answers and the call returns, as it would with two processes. A blocking call made from
inside a step (a hook or callback) cannot step again and runs into its timeout.
`elk_run()` never returns in a page; use `wasm_step()` instead.

## Control API in the page

Every context of the playground that has a device also serves the control API (the `/api/` routes
of `--web`, see [the control API](../user/observability/api/control-api.md)) on the virtual network.
`Elk.addControl()` in `website/playground/js/elk.js` adds an internal endpoint named `playground-api`
(`http_control`, a free port for both its link and its HTTP side) when the runtime adopts the
context, and keeps the HTTP port on the context. An endpoint needs a device to serve, so the first
device of the context is assigned to it; that device is therefore served by an open endpoint, and
`DELETE /api/devices/{unit}` refuses it. The snapshot leaves the endpoint out, so it is neither
drawn nor numbered among the servers.

`wasm_http(port, request, len, out, cap)` of
[`src/wasm/runtime.c`](https://github.com/BolvicBolvicovic/elk/blob/main/src/wasm/runtime.c) opens a
TCP socket to `127.0.0.1:port` on that network, sends the raw request and reads until the server
closes the connection (the API always answers `Connection: close`), stepping the contexts while it
waits. It returns the reply length, `-2` when the reply does not fit in `cap` and `-1` for any
other failure (nothing listens, the timeout of 2 seconds, a call made from inside a step).
`Elk.http(context, method, path, body)` wraps it, growing the buffer up to 4 MiB, and returns
`{ status, body }`. `Elk.apiCall(method, path, body)` picks the context: a `/api/devices/{unit}/...`
route goes to the context that holds the unit (a 404 reply when none does); `GET /api/devices`,
`/api/endpoints` and `/api/remotes` are the contexts' arrays joined in node order, without the
`playground-api` endpoints; any other route goes to the first context that has an API. The worker's
`http` command (`{ id, method, path, body }`) runs it and answers with an `http-reply` message
(`status` and `body`, or `error`); the page reaches it through `api` (`website/playground/js/api_worker.js`,
see [the web UI](webui.md)). A request cannot be made from a node's hook or callback: the step it
runs in cannot be stepped again.

## Limits

- A fixed table of 128 sockets, 4 KiB buffered per TCP direction, 4 datagrams queued per UDP
  socket; `wasm_reset()` closes every socket after the contexts are destroyed.
- What a node cannot use (serial ports, PTYs, TLS) is in [Limits](../user/playground.md#limits) of the playground page; real files are unavailable too.
