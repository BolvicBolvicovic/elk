# `(tui MS)`

Shows the point values of every device of the context, in the terminal: the command-line counterpart of
the [web UI](../observability/web-ui.md) (`--web`).

## Syntax

```scheme
(tui MS)
```

## Default

Off. `MS` is the refresh interval in milliseconds, 10 to 60000.

## Valid in

- top level, once

## Behaviour

The terminal UI belongs to the context, not to an endpoint: it shows every device of the file, also
when the file has no `(endpoint ...)` form (the devices are then only simulated). The command-line
option `-t, --tui[=MS]` turns it on and wins over the file. From a program, use
`elk_set_tui()` / `Context.set_tui()`.

- **On a terminal** (stdout is a terminal, `TERM` is not `dumb`, the log format is not JSON) one
  table is redrawn in place. The first line shows the refresh interval, the rate achieved between the
  last two redraws, the local time and the number of devices and points; then come the columns unit,
  table, address, type and value, one line per point, plus a `NOTE` column with the
  [`(note ...)`](points/point.md) of the point when at least one shown point has one. The table never exceeds the terminal height: when
  it does not fit the last line says `... N more points`. Log lines would corrupt the drawing, so
  while the table is on they are kept (the last six) and shown in a pane below it, and written to
  stderr once when it stops (the pane is erased first). The summary and PTY paths printed before the
  start stay above the table. On Windows the console must support virtual-terminal sequences
  (Windows 10 or newer).
- **Otherwise** (a pipe, a file, or `--log-format json`) the view prints a full snapshot first and then
  only the points whose value changed, one line per point, as `unit U table A = VALUE` or as a JSON
  object with `--log-format json`. A point with a unit gets ` unit` after the value in text lines and
  `"unit":"..."` in JSON lines (the Modbus id is `"modbus_id"` there); a point with a note gets `  # note` and `"note":"..."`. Log lines stay on stderr.

Values are decoded as configured: integers and floats as numbers, coils and discrete inputs as `0` or
`1`, string points as quoted text. Reads go through the device like a host read, so ramps, models and
clocks show their value at the time of the redraw and nothing changes on the wire. The view is drawn
by `elk_step()` and `elk_run()` (and so by a Python `Endpoint.serve()` or `Context.serve_all()`);
`elk_endpoint_step()` alone does not draw it.

## Errors

- `(tui 9): expected (tui MS) with MS from 10 to 60000`: use a number of milliseconds in that range.
- `(tui 100) (tui 200): tui is given more than once`: write the form once.
- `endpoint: show-registers belongs to the context, not an endpoint; write (tui MS) at the top level`:
  the terminal UI was `(show-registers MS)` inside `(endpoint ...)`; move it to the top level and
  rename it to `tui`.

## Examples

```scheme
(tui 250)

(endpoint "tcp" (transport tcp) (port 1502))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (ramp (from 0) (to 100) (step 1) (every-ms 100))))
```

## See also

- [Command line](../command-line.md)
- [Logs](../observability/logs.md)
- [http-ui](endpoint/http-ui.md)
