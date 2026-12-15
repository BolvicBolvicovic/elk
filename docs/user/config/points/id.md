# `(point (id ...))`

Sets the per-protocol addresses of a point: an optional Modbus mapping and an optional MQTT topic.

## Syntax

```scheme
(id [(modbus (coil ADDRESS))] [(mqtt "/topic")])
```

## Default

none: a point without `(id ...)` is unmapped and not published

## Valid in

- `(point ...)`

## Behaviour

**(modbus (TABLE ADDRESS))** maps the point into a Modbus table. `TABLE` is `coil`, `discrete`,
`input` or `holding`, and `ADDRESS` is the address the client sends on the wire (0-65535); if your
device's manual says "40001", that is address `0` of the holding table. A point without
`(modbus ...)` is unmapped: it keeps its value in itself (no Modbus id in C, `Space.NONE` in Python) and only
the host API (by point name) and MQTT reach it. Two points may not overlap.

**(mqtt "/topic")** publishes the point over MQTT when its value changes, below the prefix of the
device's [`(id (mqtt "/prefix"))`](../device/id.md). The full topic is

```text
broker-address:port/device-prefix/point-topic
```

The topic is 1 to 255 bytes and may not contain the wildcards `+` or `#`. A point with a topic on a
device without a prefix is an error, and two points of one device may not publish the same topic.
With `(count N)` only the first copy is published. See [`(remote (transport mqtt))`](../remote/mqtt.md).

The same `(id ...)` form addresses a device, where `modbus` holds the unit id rather than a table and
an address; see [device id](../device/id.md).

## Errors

- `(id ...): unknown option 'X'. Allowed: modbus, mqtt`: typo in the id.
- `expected (modbus (coil 0)), (modbus (discrete 0)), (modbus (input 0)) or (modbus (holding 0))`: the mapping is not one of the four table forms.
- `unknown space 'X' (use coil, discrete, input or holding)`: typo in the table name.
- `address must be between 0 and 65535`: the address is out of range.
- `the mqtt topic must be 1 to 255 bytes without '+' or '#'`: use a literal topic segment.
- `point: modbus moved into (id ...); write (id (modbus ...))` (or `mqtt`): the old point keys
  `(modbus ...)` and `(mqtt ...)` are no longer accepted; put them inside `(id ...)`.

## Examples

```scheme
(device "boiler" (id (modbus 17) (mqtt "/boiler"))
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32) (static 3.14) readable writable)
  (point "switch" (id (modbus (coil 0))) readable writable)
  (point "signal" (id (mqtt "/signal")) (type float32) (ramp (from 0) (to 100) (step 1))))
```

`temperature` is holding 0 and is published at `broker-address:port/boiler/temperature`; `switch` is
coil 0 and is not published; `signal` is unmapped and published at `broker-address:port/boiler/signal`.

## See also

- [point](point.md)
- [device id](../device/id.md)
- [MQTT remote](../remote/mqtt.md)
- [count](count.md)
