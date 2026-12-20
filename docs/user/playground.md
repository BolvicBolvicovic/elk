# Playground

The [playground](https://bolvicbolvicovic.github.io/elk/playground/) runs elk in your
browser: the library is compiled to WebAssembly, so nothing is installed and nothing leaves the
page. Servers listen on a network that exists only inside the page.

## Using it

1. Pick an **Example** (or keep the first one) and press **Run** (Ctrl+Enter).
2. The right side is the graph of what runs, one column each for the clients the nodes open, the
   servers, the devices and the remotes, with a line from a client to the server it talks to and
   from a server to each device it serves. A line lights up while its server answers requests.
   Each node logs in its own card: the card of the client it opens, else the card of the first
   device it adds (what `printf` or `print` writes, and the library's messages while it runs).
3. Send a one-off request with the **One-off request** bar: pick the server, the unit id, a
   function, an address, then **Send**. Its reply, its errors and what it causes the library to
   print appear in the console below; the console shows nothing else, and the request gets no card.
4. Change things while they run:
   - click a device card (or its **points** button) to open the device panel in place of the graph:
     the same points table and **Write** card as the `#device/UNIT` page of [`--web`](observability/web-ui.md),
     with one tab per table (coil, discrete, input, holding), the kind and access of each point and
     the values, read again with every update. Click an address to fill it in the Write card (or **Pin** a point at the value shown, and **Release** it), then
     **Set value** sets the decoded value from the device side (the point then belongs to the host, so
     clients can no longer write it; see [host and client writes](library/library-device.md)) and
     **Write raw** writes registers. For a numeric point a slider also appears, which sets the value as you drag
     (limited to ten writes a second) and has its own **Release**. **Slide preset** plays a sine, ramp or step of an amplitude and period around the
     slider value for a number of seconds, from the page (a point's `(ramp ...)` runs in the device instead). Tick **Plot** on points (up to eight) and switch to the **Plot**
     view for the chart of the `--web` page (one lane per point, stacked, each with its own vertical axis, which the legend entry can collapse or pin to a range): zoom, pan, drag to measure, `CSV: window` and `CSV: all` to download the plotted samples, **Add point** under it for
     points of any table, one legend entry per series. **Refresh every** sets how often the panel
     reads the values (the rate shows beside it) and **Refresh now** reads at once; **Pause** of the
     page stops the readings too. The cross (or Esc) goes back to the graph. **Add or remove devices** under the graph and **Points and functions** in the
     panel add and remove devices, endpoints, remotes, static points, functions and Modbus objects (FIFOs, file records, CANopen objects) of the running nodes, as on the
     [`--web`](observability/web-ui.md) page. The first device of each node is also served by the page's own control
     endpoint, so it cannot be removed;
   - the **Faults** card of the device panel lists the [faults](config/faults/index.md) set on the
     device (also one set by a config or a node's code) with a **Clear** button each, and sets one:
     pick the kind (delay, drop, error, ...); the form shows only the fields of that kind
     (`delay_ms` for delay, `code` for error, `mode` for corrupt). The **Active faults** tile counts
     them, and the device's card in the graph shows a chip per fault. A device that has point
     actions also gets an **Actions** card with their parameters, which take effect from the
     action's next run;
   - **+ endpoint fault** on a server adds an [endpoint fault](library/library-endpoint-faults.md)
     (delay, drop, disconnect, corrupt or restart) that damages every reply on the wire, whichever
     device built it; `delay_ms` is the added delay for delay and the down time for restart;
     a chip on the card lists every endpoint fault that is set (also one set by a config or a
     node's code); click a chip to clear it. A fault chip, of a device or a server, shows the
     fault's percent, or "scheduled" for one that fires by its
     [schedule](config/faults/schedule.md).
5. While it runs, **Run** turns into **Pause**: the page stops stepping the servers and calling
   `loop()` until **Resume**, so the client nodes go quiet. **Restart** (or
   Ctrl+Enter) runs everything again from the code as it is now, with empty logs.

## Editor

The editor completes as you type, from the same sources as this documentation; Ctrl+Space opens
the list anywhere; Tab or Enter accepts the selected suggestion (with no list open, Tab indents). Each suggestion shows its signature or syntax and a one-line summary, and config
keys link to their reference page. It also offers the names your code declares that are visible
at the cursor: in C the parameters and earlier locals of the enclosing blocks and the file's
functions, globals, types and macros; in Python the names of the enclosing function, the module and
its imports; in a config the variables, params and states of the machine or point action around the
cursor (and `self` in an action). The code area and the completion list use the colours of the
code blocks of this documentation, in the light and the dark theme: the typed part of each name is
bold, the icon takes the colour of the kind of name (function, field, constant, type) and the
selected row is a band of the accent colour.

- Scheme: after `(`, only the keys valid in the surrounding form (inside `(holding ...)`, the
  behaviours; inside `(ramp ...)`, `from`, `to`, `step`, ...).
- C: every `elk_*` function, type and constant; a function is inserted with its parameters as
  placeholders (Tab moves to the next one). After `.` or `->`, struct fields.
- Python: after `elk.`, the package's classes and functions; after `ctx.`, `dev.` or any name
  assigned from them (`dev = ctx.add_device(...)`), that class's methods.

Inside the parentheses of a C `elk_*` call or of a Python call of the package (or a method of a name
whose class is known), a tooltip above the call shows the signature with the parameter you are typing in
bold, and a summary; in Python a keyword argument (`value=`) selects its own parameter. In C, when the parameter you are typing has an enum type (a fault `kind`, a value `type`), the tooltip also lists the constants it takes. In a Scheme config,
Ctrl+click (Cmd+click on a Mac) or F1 on a key opens its reference page in a new tab.

Press `?` (outside the editor and the fields), or the `?` button of the bar, for the list of keyboard shortcuts: running, suggestions, the reference of a key, and renaming and moving the node tabs.

An error is marked on its line, with the message under the editor: a compile error in C, an exception in Python, a mistake in a Scheme config (the line of the form it is about).

## Nodes

A playground is a list of nodes, shown as tabs above the editor. **+ Add** creates one from a
template. Double-click a tab, or focus it and press F2, to rename the node: Enter keeps the name, Escape
keeps the old one. A name is not empty, has at most 40 characters and is not another node's name. Every node describes the devices and servers it adds, and the page builds them into a
context of its own, in tab order. Drag a tab onto another, or press Alt+Left or Alt+Right on a focused tab, to
move it: the order is the build order, so the next run uses the new one. The ⧉ button of a tab copies the code of that node to the clipboard. Nodes talk to each other over the network, as separate programs
do. An error stops the run, selects the node that failed and shows the message under the editor.

- **Scheme config**: a [config file](config/format.md), exactly as `elk --config` reads it.
- **C device**, **C client**: C against the real [library API](library/library-start.md) (`#include
  <elk.h>`), compiled in the page. Before the run, the node's `const elk_options_t* setup(void)`
  returns what it adds, as the [options of `elk_build()`](library/library-build.md); the page builds
  them. While it runs, `void loop(elk_t* ctx)` is called every second with the built context, as
  Arduino's `loop()` is. Both are optional: a client has no `setup()`. `printf` writes to the node's
  card. Blocking client calls work: while one waits, the servers of the
  page answer it. A compile error points at its line.
- **Python device**, **Python client**: Python with the real [Python package](python/python-start.md)
  (`import elk`). Same shape as C: `setup()` returns the `elk.BuildDesc` of what the node adds
  (`Context.build()`), `loop(ctx)` runs every second with the built `elk.Context`, `print` writes to the node's card, and an exception points at its line.

### C nodes

The C compiler is [xcc](https://github.com/tyfkda/xcc), a small C11 compiler. A node is linked
against the library itself, so every `elk_*` function and type works as in a native program.
The C library is limited to `printf`, `puts`, `putchar`, `snprintf`, the `str*`/`mem*` basics,
`abs`, `atoi` and a few `<math.h>` functions; there is no `malloc` and no files. Each node has
256 KiB for its globals and stack, and room for 64 function pointers (hooks).

### Python nodes

Python runs in [Pyodide](https://pyodide.org) (CPython compiled to WebAssembly), which the page
downloads from the jsDelivr CDN the first time a run has a Python node (about 7 MB, then cached by
the browser). Such a run moves every node into Pyodide's instance; each node still has its own context. The page has no threads: `Endpoint.start()`, `Context.serve_all()` in
thread mode and other calls that start a thread fail; servers made with `ctx.serve()` or
`ctx.serve()` of a loaded config endpoint runs without them, stepped by the page. Only the standard library and
`elk` are installed.

### Keeping and sharing

The nodes are saved in your browser's storage (`localStorage`) as you edit and come back the next time you open the page. Nothing is sent anywhere: no server stores them. A playground has at most 32 nodes (**+ Add** stops there), so that what is saved can be read back. **Share** puts the code of every node in the address bar, compressed, and copies the link; whoever opens it sees the same nodes (their own saved ones are replaced when they edit). The link of a big playground is long (the page says so past 8000 characters) and some sites cut long links. A link that cannot be read (damaged, cut, from another version) shows the first example and a message.

### Files

**Export** downloads the selected node as a file of its language (`.scm`, `.c` or `.py`), and **Export all** every node as one `.json`. The file of a node starts with a comment on running it outside the page: `elk --config FILE` (and `--web`) for a [config](config/format.md), a `main()` around `setup()` and `loop()` linked with libelk for [C](library/library-start.md), and a short asyncio program with `ELK_LIB` for [Python](python/python-start.md). **Import** adds nodes from `.scm`, `.c`, `.py` and `.json` files (the language comes from the extension, the name from the file name, and that header is dropped); a name already taken gets " (2)". Everything stays in your browser.

## Limits

- Serial ports, PTYs and TLS are not available; every network transport is (TCP, UDP and the RTU and
  ASCII framings over both). Host names resolve to `127.0.0.1`.
- At most 128 sockets. A node that loops forever (a C `setup()` or `loop()`) stops when you press
  **Restart**.
