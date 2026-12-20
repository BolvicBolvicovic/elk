# Web UI

In this page we open the browser UI and use it to watch a running server and change it. The UI is served by the HTTP endpoint. It is one self-contained page (no external resources,
no frameworks) over the [control API](api/control-api.md) that shows and changes a running server:
tables and values, and faults. It is off by default.

## Opening it

Any of these turns it on; the UI needs the [runtime control API](api/control-api.md), so each also
turns control on, with the usual WARN in the log.

- Command line: `elk --web CONFIG.scm` (or `-w`). Without an `(http ...)` section in the config
  it listens on `127.0.0.1` port `9102`; with one it reuses that address and port.
- Config: `(endpoint (http (ui on)))`, see [ui](../config/endpoint/http-ui.md).
- Library: `http_ui` in `elk_endpoint_t` (Python `EndpointOptions.http_ui`), with
  `http_address` set.

The start-up summary (and `--check=verbose`) prints the address, for example
`web UI on http://127.0.0.1:9102/`. Open it in a browser on the same machine.

## Using it

The page opens on the overview, a graph of what runs. Each device has its own page with a
`Table`/`Plot` switch, a refresh control, a write form and a faults panel. Everything the UI does
goes through the [control API](api/control-api.md).

### Pick a page

The **Show** selector at the top lists the overview and the configured devices. A device page has
its own address, `#device/UNIT` (for example `http://127.0.0.1:9102/#device/1`), so it can be
bookmarked and the browser's back button returns to the overview. Opening another device clears
the plot selection, which belongs to the device.

### See what runs

The overview draws the server as a graph, the same one as the [playground](../playground.md). It has four kinds of node:

- **Clients**: the connected Modbus clients.
- **The server**: its transport, its open connections and its answered requests.
- **Devices**: the unit id and the points per table of each one.
- **Remotes**: sent, ok and failed requests, and the last error. A remote shows its [state](../explanation/supervision.md#the-four-states) (`starting`, `up` or `down`) and is marked when it is down.

A line goes from the clients to the server and from the server to each device, and it lights up while requests come in. The [remotes](../config/remote/index.md) are those of the context.

The server card lists the state of every endpoint of the context when there are several, and is marked when one is down or stopped. It also lists the [endpoint faults](../library/library-endpoint-faults.md) as chips, including ones set by a config or the library. A chip shows the fault's percent, or "scheduled" for one that fires by its [schedule](../config/faults/schedule.md). The **+ endpoint fault** form sets and clears them [over the API](api/api-set-fault.md).

A click on a device card (or its **open** button) opens that device's page.

While the overview is shown, the graph reads
[List devices](api/api-list-devices.md), [List remotes](api/api-list-remotes.md), [List endpoints](api/api-list-endpoints.md), [List endpoint
faults](api/api-list-faults.md) and the [metrics](metrics/metrics.md) every second; it stops with
**Pause**. A device page reads only its own points.

### Browse points

One tab per table (`coil`, `discrete`, `input`, `holding`) lists the configured points, 50 per
page, from [List points](api/api-list-points.md). Each row shows:

| Column | Content |
|---|---|
| Address | as sent on the wire |
| Type | the data type; strings show their register count |
| Kind | `static`, `ramp`, `model`, `clock` or `machine`, plus a read-only marker |
| Value | decoded in the browser from the raw registers, honouring word and byte order |
| Raw | the registers as read |
| Unit | the [`(unit ...)`](../config/points/point.md) of the point; the column is hidden when no point of the table has one |
| Note | the [`(note ...)`](../config/points/point.md) of the point in muted text; the column is hidden when no point of the table has one |
| Plot | a checkbox that puts the point on the chart (not for strings) |
| Pin | `Pin` holds the point at the value shown, as [setting a value](api/api-set-value.md) does; the kind column then shows a `pinned` chip and `Release` gives the point back to the device ([release](api/api-release-value.md)). A refusal (a machine drives the point, a value outside its range) is shown above the table. Not for strings |

### Slide a value

Click an address (or type one in `Address` of the `Write` card) and, for a numeric point, a slider
appears. Dragging it sets the decoded value like `Set value` does, so the point is pinned; `Release`
gives it back to the device. The range is the point's `(range ...)` when it has one, else the limits
of its type; for a 32 or 64-bit integer or a float the `Slider from` and `to` boxes set the span.
The page sends at most one write at a time and ten a second, and only the latest position, so a fast
drag does not use up the connections the endpoint allows next to the reads.

Under the slider, `Slide preset` plays a shape for you: `sine`, `ramp` (a rising sawtooth) or `step` (a
square wave) of `±` amplitude and `period s` around the slider's value, for `for s` seconds (0 = until you
press `Stop`). It moves the slider and writes the values as the slider does, held inside its range. It runs
in the page, unlike a point's [`(ramp ...)`](../config/behaviours/ramp.md) which the device runs: it stops when
you leave the device or change table, close the page or press `Stop`, and the point stays pinned at the
last value until released.

### Add and remove what runs

The overview has an `Add or remove` card, and every device page a `Points and functions` card. They call
the [add and remove routes](api/control-api.md) of the control API; a refusal of the server is shown under
the form.

| To do this | Do this |
|---|---|
| Add a device | `New device`: a unit id (0 to 255) and an optional name. It is listed under the form with `Open` and `Remove` |
| Remove a device | `Remove` in that list, or `Remove device` with a unit id. Only a device that no open endpoint serves can go |
| Serve a new device | on its page, `Endpoint`: a name and `Attach`. **A running endpoint serves the devices it had when it opened**, so the new device answers clients only once an endpoint opens after that; its page and the API work on it at once |
| Add an endpoint | `New endpoint` on the overview: a name, link (`tcp` or `udp`), framing (`mbap`, `rtu` or `ascii`), and optionally an address and port. It serves the devices assigned to its name **as they are when it opens**, so attach the devices first (the request is refused without one) |
| Add a remote | `New remote`: a name, the unit id of the PLC's device, and link, framing, address (an IP) and port as for an endpoint |
| Remove an endpoint or a remote | `Remove` in the list under the card. The endpoint that answers the page cannot remove itself (the server says so); a remote a device uses stays until that device is removed |
| Add a Modbus object | on a device page, `FIFO` (an address and up to 31 values), `File record` (file, record and values) or `CANopen object` (node, index, subindex and byte values): `Add` creates it (an existing one is refused), `Remove` deletes it. Clients read them with the FIFO, file and CANopen function codes |
| Add a point | `New point`: name, type and, for a point clients can reach, a table and an address; optional start value, unit and range. Static points only |
| Remove a point | `Remove point` and its name (autocompleted from the table on screen) |
| Add a function | `New function`: a name, a function code (1 to 127) and the cases as in a config's `(function ...)`, such as `(on (modbus "01") (reply "AA BB"))` |
| Remove a function | `Remove` in the function list, also for one a config made |

A device the API lists is one an endpoint serves, so the overview list shows the devices added from the page,
not those of the config.

### Keep values fresh

The visible page is read again every second. The `Refresh every` selector goes from 10 ms to 10 s,
shows the rate actually achieved in the header and is remembered by the browser; a tick is skipped while the
previous read is still running. Reads are batched (one request per run of adjacent points) and only
happen while the browser tab is visible. `Pause` stops refreshing and `Refresh now` reads once.

### Change a value

Click an address in the list, then either set the decoded value of the point
([Set a value](api/api-set-value.md)) or write raw registers from that address, comma-separated
([Write values](api/api-write-values.md)). A refusal from the server (a string point, a
machine-driven point, an undefined address) is shown under the form.

Writes act on the running device as the API does: a raw write turns a ramp or model into a static
value, and a value write holds the point until the device restarts.

### Inject faults

The faults panel lists the faults of the device with a `Clear` button each, and a form to set one:
the kind, `percent`, and `delay_ms`, `code` or `mode` where the kind takes them
([Set a fault](api/api-set-fault.md)). Faults that come from a schedule are marked `scheduled`;
setting a fault over one replaces it.

[Custom faults](../config/faults/custom.md) are listed in the same table with the kind `custom`, the
name, the target (`device` or a point such as `holding 10`), the trigger (`30%`, `2 of every 3`,
`schedule (N steps)`) and their filters (function codes, address range), each with a `Clear` button
([Clear a fault](api/api-clear-fault.md)). They count in the Active faults tile. The form cannot
create one: a custom fault runs a handler, so it is made in the config or the library.

### Change action params

When the device has [point actions](../config/actions/index.md), an `Actions` panel lists each one
(point, event, name) with an input and a `Set` button per param, from
[List actions](api/api-list-actions.md). `Set` calls [Set an action param](api/api-set-action-param.md);
the new value is used from the action's next run, and a refusal is shown under the table. The panel
shows the values read when the device was selected: reselect the device to read them again.

### Plot values over time

Switch to `Plot` to chart up to 8 points of any table. Tick them in the `Plot` column, or use
`Add point`: pick a table, type in the box to filter its points by address or label, tick the ones
you want in the dropdown (click, or Up/Down and Enter) and press `Add ticked`. The legend shows
colour, address, type and latest value, with a `×` to remove a series.

Each plotted point has its own lane, the lanes stacked one above the other: a lane has its own
vertical axis, fitted to that point's values, so a point that swings between 0 and 1 is not flattened
by one that reads 60 000. They share the time axis, the window, the scrollbar and the measure band,
which spans every lane.

The legend entry of a lane is its header: `▾`/`▸` collapses the lane to its title or expands it, the
selector sets the vertical range (`y: auto` fits the values in view, `y: min/max` takes the two numbers
you type, `y: point range` uses the point's `(range ...)` and is off for a point without one), and the
unit of the point (`(unit "...")`) follows its name. The choices are remembered by the browser for each
device and point, and apply again the next time the point is plotted.

Every plotted point is sampled on each refresh, in both views, and the browser keeps the last
5 minutes (at most 30 000 samples). They are lost on reload.

| To do this | Do this |
|---|---|
| Change the time window (1 s to 5 min) | `-`/`+` buttons or the vertical wheel over the chart; remembered by the browser |
| Follow now | `Live` button (pressed while following), End, or scroll to the newest sample |
| Look back in time | horizontal wheel or trackpad, Shift and the wheel, Left/Right keys (Home: oldest), or the scrollbar under the chart; this leaves live mode and the view stays at fixed times |
| Freeze the view | `Pause` |
| Save the data | `CSV: window` downloads the samples in view, `CSV: all` every kept sample, as `plot.csv`: a `time_s` column (seconds since the plot started) and one column per point named `space address name (unit)`, empty where a point has no sample at that instant. Nothing is sent anywhere |
| Measure | drag across the chart and release: a band stays until you click, press Esc or drag again, and the line under the chart gives `Δt` and each point's value at both edges and the difference |

Times on the axis, the window range and the measure line are elapsed since the plot started (`m:ss`, with milliseconds on short windows), not the clock of the machine. `Reset` clears the samples of every plotted point and restarts the time at `0:00`; the ticked points stay. The vertical axis of each lane fits its own values and labels them in full (the left margin widens for a long number, such as a 64-bit counter), bits are
drawn as steps and a failed read leaves a gap. Dense series are reduced to the minimum and maximum of
each pixel column, so drawing cost does not depend on the sampling rate.

## Security

There is no authentication: anyone who can reach the port can change device state and inject faults.
The defaults keep it on loopback. Do not expose it on an untrusted network; put it behind a reverse
proxy or firewall that does the access control.

Because a browser on the same machine can be tricked into talking to a local server, `/api/` and the
page also check each request:

- **Host** (DNS rebinding): the `Host` header, port ignored, must be `localhost`, `127.0.0.1`,
  `[::1]`, the specific address (the name as written when `address` is a host name; a client that
  uses the resolved IP address needs `allowed-host`), or a name from [allowed-host](../config/endpoint/http-allowed-host.md).
  With a wildcard bind (`0.0.0.0`, `::`) any IP literal is also accepted, so a DNS name must be
  listed with `allowed-host` (library: `http_allowed_hosts`, comma-separated). Otherwise the answer is 403.
  A request without a `Host` header (HTTP/1.0, for example `curl -0`) is allowed.
- **Origin** (CSRF): a request that changes state (anything but GET and HEAD) and carries an `Origin`
  header must have `Origin: http://<the request's Host>` and `Content-Type: application/json`;
  otherwise 403. Scripts and `curl`, which send no `Origin`, are not affected.

`/healthz`, `/readyz` and `/metrics` are never checked, so probes and Prometheus can use any name.

## Where next

The UI is a front end for the control API, which a script can use directly. The pages below describe the endpoint it runs on, the API behind it and the command-line switch that turns it on.

- [Health, readiness and metrics endpoint](http-endpoint.md)
- [Runtime control API](api/control-api.md)
- [Command line](../command-line.md)
