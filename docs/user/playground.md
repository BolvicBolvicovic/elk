# Playground

The [playground](https://bolvicbolvicovic.github.io/mogbus/playground/) runs mogbus in your
browser: the library is compiled to WebAssembly, so nothing is installed and nothing leaves the
page. Servers listen on a network that exists only inside the page.

## Using it

1. Pick an **Example** (or keep the first one) and press **Run** (Ctrl+Enter).
2. The right side shows what runs: servers on the left, devices on the right, a line from each
   device to the servers that serve it. A line lights up while its server answers requests.
3. Talk to a server with the **Client** bar: pick the server, the unit id, a function, an address,
   then **Send**. Replies and errors appear in the log below.
4. Change things while they run:
   - click a holding register or coil value to set it from the device side (the point then belongs
     to the host, so clients can no longer write it; see
     [host and client writes](library/library-device.md));
   - **+ fault** on a device adds a [fault](config/faults/index.md) (delay, drop, exception, ...);
     click a fault to clear it.
5. Edit the code and press **Run** again: everything restarts from the code.

## Editor

The editor completes as you type, from the same sources as this documentation; Ctrl+Space opens
the list anywhere. Each suggestion shows its signature or syntax and a one-line summary, and config
keys link to their reference page.

- Scheme: after `(`, only the keys valid in the surrounding form (inside `(holding ...)`, the
  behaviours; inside `(ramp ...)`, `from`, `to`, `step`, ...).
- C: every `mogbus_*` function, type and constant; a function is inserted with its parameters as
  placeholders (Tab moves to the next one). After `.` or `->`, struct fields.
- Python: after `mogbus.`, the package's classes and functions; after `ctx.`, `dev.` or any name
  assigned from them (`dev = ctx.add_device(...)`), that class's methods.

An error is marked on its line, with the message under the editor.

## Nodes

A playground is a list of nodes, shown as tabs above the editor. **+ Add** creates one from a
template. Every node adds devices and servers to the same context, in tab order, so a later node
can put devices on a server an earlier node started. An error stops the run, selects the node that
failed and shows the message under the editor.

- **Scheme config**: a [config file](config/format.md), exactly as `mogbus --config` reads it.
- **C device**, **C client**: C against the real [library API](library/library-start.md) (`#include
  <mogbus.h>`), compiled in the page. The node defines `void setup(mogbus_t* ctx)`, called once on
  **Run** with the shared context, and may define `void tick(void)`, called every second while it
  runs. `printf` writes to the log. Blocking client calls work: while one waits, the servers of the
  page answer it. A compile error points at its line.
- **Python device**, **Python client**: Python with the real [Python package](python/python-start.md)
  (`import mogbus`). Same shape as C: `setup(ctx)` gets the shared `mogbus.Context`, `tick()` runs
  every second, `print` writes to the log, and an exception points at its line.

### C nodes

The C compiler is [xcc](https://github.com/tyfkda/xcc), a small C11 compiler. A node is linked
against the library itself, so every `mogbus_*` function and type works as in a native program.
The C library is limited to `printf`, `puts`, `putchar`, `snprintf`, the `str*`/`mem*` basics,
`abs`, `atoi` and a few `<math.h>` functions; there is no `malloc` and no files. Each node has
256 KiB for its globals and stack, and room for 64 function pointers (hooks).

### Python nodes

Python runs in [Pyodide](https://pyodide.org) (CPython compiled to WebAssembly), which the page
downloads from the jsDelivr CDN the first time a run has a Python node (about 7 MB, then cached by
the browser). Such a run moves every node into Pyodide's instance, so Scheme, C and Python nodes
still share one context. The page has no threads: `Server.start()`, `Context.serve_all()` in
thread mode and other calls that start a thread fail; servers made with `ctx.serve()` or
`ctx.serve_config()` run without them, stepped by the page. Only the standard library and
`mogbus` are installed.

## Limits

- Serial ports, PTYs and TLS are not available; every network mode is (TCP, UDP and the RTU and
  ASCII framings over both). Host names resolve to `127.0.0.1`.
- At most 128 sockets. A node that loops forever (a C `setup()` or `tick()`) stops when you press
  **Run** again.
