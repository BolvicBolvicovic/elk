# `(point "NAME" ...)`

Defines one named signal of the device, with an optional Modbus mapping, client access and
MQTT topic.

## Syntax

```scheme
(point "NAME"
  (id (modbus (coil ADDRESS)) (mqtt "/topic"))  ; both optional; one may be left out
  (access read-write)       ; optional: read-write (default), read-only, write-only or private; see Behaviour
  (type ...)                ; registers only, default u16
  (word-order ...)          ; 32- and 64-bit types only, default high-first
  (byte-order ...)          ; registers only, default big
  (length N)                ; (type string) only: registers, 1-123
  (padding ...)             ; (type string) only: nul (default) or space
  (static VALUE)            ; or (ramp ...), (sine ...), (lag ...) or (clock FIELD): only one. None: 0 / off
  (noise ...)               ; optional, registers only: added to any of the above
  (degradation ...)         ; optional: drift, noise growth, stuck and fail over time
  (count N)                 ; optional: repeat for N consecutive points
  (on-read ...)             ; optional: action run on every client read (single mapped points only)
  (on-write ...)            ; optional: action run after a client write (writable mapped points only)
  (range (min N) (max N))   ; optional, numeric points only: the value stays inside
  (unit "Text") ; optional unit of the value, at most 15 bytes, numeric points only
  (note "Text"))            ; optional comment, at most 127 bytes, shown next to the point
```

## Default

an unmapped point that holds `0` (or off); only the host API (by point name), MQTT and the terminal view can see it

## Valid in

- `(device ...)`

## Behaviour

**The name** is 1 to 63 lowercase letters, digits or `-`, in double quotes. It names the point for
humans, for the host side (`name` in [List points](../../observability/api/api-list-points.md),
`elk_point_t::name` in the [C library](../../library/library-device.md)) and for MQTT. With
`(count N)` the first copy keeps the name and the copies are auto-named `name-2` to `name-N`.

**`(id ...)` holds the point's protocol ids**, the same form a device uses: `(modbus ...)` maps the
point into one of the four Modbus tables below and `(mqtt "/topic")` publishes it. Both are optional,
and so is the id itself. Use the table your real device uses:

| Entry | Table | Holds | Function codes |
|---|---|---|---|
| `coil` | Coils | on/off | 01, 05, 15 |
| `discrete` | Discrete inputs | on/off | 02 |
| `input` | Input registers | numbers | 04 |
| `holding` | Holding registers | numbers | 03, 06, 16, 22, 23 |

`ADDRESS` is the Modbus address as the client sends it on the wire (0-65535). If your device's manual
says "40001", that is address `0` of the holding table; "40101" is `100`.

**A point without `(modbus ...)` is unmapped**: it keeps its value in itself (no Modbus id in C,
`Space.NONE` in Python) and no Modbus client can reach it. The host reads and writes it by name with
`elk_device_read()` / `elk_device_write()` (Python `get_value()` /
`set_value()`), an MQTT publisher publishes it and `--tui` shows it with its name. Machine
expressions and point actions address values by table and address, so they cannot use it.

**Access** says what a client may do with a point. Without `(access ...)` a point is `read-write`: clients
read it, and write it when it is a coil, holding or unmapped point.

| `(access ...)` | Client reads | Client writes |
|---|---|---|
| `read-write` (default) | served | served (coil, holding and unmapped points) |
| `read-only` | served | refused |
| `write-only` | refused | served |
| `private` | refused | refused |

- A refused client read (FC 01-04) of the point's addresses fails with
  exception 02 (illegal data address), exactly like an undefined address.
- A refused client write fails as a whole with exception 02, and a ramp or sine on the point keeps moving.
  A served client write turns a setpoint or a ramp into a static value (see [client writes](../behaviours/client-writes.md)).
- `read-only` and `private` need a coil, holding or unmapped point: on a discrete or input point they are an error, because clients never write those tables anyway.
- Host reads and writes through the [C library](../../library/library-start.md), the
  [control API](../../observability/api/control-api.md) and [machines](../machines/index.md) always
  work, whatever the access says.

`access` is given at most once.

On an unmapped point (no `(modbus ...)`, for example only an `(mqtt ...)` id) `access` describes what the clients
of an [MQTT endpoint](../endpoint/mqtt.md) may do with it: a subscriber reads it and a publisher writes it. A Modbus
client never sees such a point. The control API and the C and Python point info report `access`.

**Addresses you do not map do not exist.** A client reading or writing one gets exception 02. Each
table has 65536 addresses; a device can have at most 8192 points in total (`DEVICE_MAX_POINTS`).

**`(mqtt "/topic")` inside `(id ...)`** publishes the point over MQTT: whenever its value changes, an
MQTT connection of the context publishes it under the device's prefix. The full topic is

```text
broker-address:port/device-prefix/point-topic
```

where the device prefix is the `(mqtt "/prefix")` of the device's [`(id ...)`](../device/id.md) form.
With `(count N)` only the first copy is published. The topic is 1 to 255 bytes and may not contain
the wildcards `+` or `#`.

**`(range (min N) (max N))`** limits the value of a numeric point to `min`..`max` (`min <= max`, both
needed). The point's start value must lie inside: a static value, a ramp's `from` and `to`, a sine's
`offset +- amplitude`, a lag's `initial` and a lag's constant goal `gain * target + offset`; the load
fails with the point's name otherwise. A bool, string or clock point refuses a range. It is listed as
`min` and `max` in [List points](../../observability/api/api-list-points.md).

- **Writes outside it are refused.** A Modbus client write that would leave the point outside gets
  exception 03 (illegal data value), and nothing of that request is written. The check is on the value
  the point would hold afterwards, so a 32-bit point written as two single-register requests can be
  refused on the first: write all of a ranged point's registers in one request. A write the point
  refuses for another reason (read-only, machine-driven, undefined address) keeps answering exception 02.
  The C and Python writes of the host (`elk_modbus_device_write_registers()`, `elk_device_write()`,
  `elk_device_write()`) fail with an error, and the HTTP value writes answer 422.
- **The model saturates at it.** A ramp, sine or lag with noise or degradation drift never leaves the
  range; it sticks at `min` or `max` like a sensor at the end of its span.
- **What is not checked:** machines and point actions (their `set!` and `(set ...)`), so a machine can
  still drive a point out of range on purpose, and value faults (an `error` or `sensor-disconnect`
  fault is the point of injecting one).

**`(unit "Text")`** names the unit of the value (`"degC"`, `"bar"`, `"m3/h"`), at most
15 bytes. It is metadata: no value, register or encoding changes, so the config still holds the raw
number. A bool, string or clock point refuses it. The unit is shown after the value in the terminal
UI's line output (and as `"unit"` in its JSON lines), in the `Unit` column of the
[web UI](../../observability/web-ui.md) and as `unit` in
[List points](../../observability/api/api-list-points.md); with `(count N)` the N points share it.

**`(note "Text")`** is a short description of the point, at most 127 bytes. It does not change what a
client sees. It is shown in the `NOTE` column of the [terminal UI](../tui.md)
(and as `# Text` in its line output and a `"note"` field in its JSON lines), in the `Note` column of the
[web UI](../../observability/web-ui.md) and as `note` in [List points](../../observability/api/api-list-points.md).
With `(count N)` the N points share the note. A `(note ...)` written directly in the device is
documentation only and is not shown.

Coils and discrete inputs are always on/off, so they need no `type`; `(type bool)` is accepted there
and says the same. They can only be `(static on/off)`. A point with no `(id (modbus ...))` is an on/off
flag when it is `(type bool)`.

## Errors

- `expected (point "NAME" ...) with the point name in double quotes`: the name is missing or not a quoted string.
- `coils and discrete inputs are always on/off: remove (type ...) or write (type bool)`: a coil or discrete point has no other type.
- `(type bool) is for coils, discrete inputs and unmapped points, not for registers`: map the point to a coil or discrete table, remove its `(id (modbus ...))`, or give it a register type.
- `the point name 'X' must be 1 to 63 lowercase letters, digits or '-'`: use a lowercase name with dashes.
- `point: option 'access' is given more than once`: keep one `(access ...)`.
- `point: expected an option like (name value), got read-only`: access is an option with a value, `(access read-only)`, not a bare word.
- `point: unknown option 'statik'. Allowed: ...`: typo. The message lists the valid names.
- `(access X): expected one of: read-write, read-only, write-only, private`: the value of `access` is not one of the four.
- `(modbus ...): expected (modbus (coil 0)), (modbus (discrete 0)), (modbus (input 0)) or (modbus (holding 0))`: the mapping is not one of the four table forms.
- `unknown space 'X' (use coil, discrete, input or holding)`: typo in the table name.
- `address must be between 0 and 65535`: the address is out of range.
- `only coil, holding and points without a Modbus id can refuse client writes (access read-only or private)`: use `read-write` or `write-only` on an input or discrete point.
- `point 'X': another point of the device has this name`: point names are unique in a device (a
  `(count N)` copy is named `X-2`, `X-3`, ..., which may clash with another point).
- `point 'X': address is already used by another point`: two points overlap. Remember 32-bit points use two addresses, 64-bit points four and strings `length`.
- `count N would exceed the 8192-point limit for one device (M already used)`: the device is full.
- `count N does not fit before address 65535`: the copies would run past the end of the table.
- `(id ...): unknown option 'X'. Allowed: modbus, mqtt`: typo inside the point id.
- `on-read needs an (id (modbus ...)) mapping` / `on-read needs a single point (remove (count N))`: actions run on one mapped point.
- `on-write is only valid on a writable point`: remove `(access read-only)` or `(access private)`, map the point to a coil or holding register, or use `on-read`.
- `note is longer than 127 bytes`: shorten the note.
- `the mqtt topic must be 1 to 255 bytes without '+' or '#'`: use a literal topic segment.
- `expected a number` / `expected a whole number`: a value has the wrong form, for example text in quotes.
- `coils and discrete inputs can only be (static on/off)`: no ramps and no `type` for bit tables.
- `syntax error: missing close paren`: a `(` has no matching `)`. The reported line is where the unclosed entry starts.

## Examples

```scheme
(endpoint "ep" (address "127.0.0.1") (port 15020))
(device "boiler" (id (modbus 17) (mqtt "/boiler")) (endpoints "ep")
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32) (static 3.14)
         (note "deg C"))
  (point "switch" (id (modbus (coil 0))))
  (point "signal" (type float32) (ramp (from 0) (to 100) (step 1)))
  (point "bank" (id (modbus (holding 10))) (type u16) (count 3) (access read-only)))
```

The `"signal"` point is unmapped: the host API and MQTT use it, clients cannot. `"bank"` maps
`holding-10` to `holding-12` as `bank`, `bank-2` and `bank-3`.

Read the first address, then one that is not mapped:

```bash
./tools/modbus_probe.py holding 0 1
./tools/modbus_probe.py holding 5 1   # no point at 5: exception 02
```

## See also

- [type](type.md)
- [count](count.md)
- [id](id.md)
- [device id](../device/id.md)
- [point actions](../actions/index.md)
- [behaviours](../behaviours/index.md)
