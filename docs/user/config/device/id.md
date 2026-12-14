# `(device (id ...))`

Sets the per-protocol addresses of the device: its Modbus unit id and its MQTT topic prefix. Both
are optional: a device with no id simulates its points and nothing more.

## Syntax

```scheme
(id [(modbus UNIT)] [(mqtt "/prefix")])
```

## Default

none: a device with no `(id ...)` has no protocol id, so it only simulates its points. Give it
`(modbus UNIT)` before an endpoint serves it. At most once per device.

## Valid in

- `(device ...)`

## Behaviour

**(modbus UNIT)** is the Modbus unit id (slave address) the device answers to. In `tcp` and `udp` the
range is 0-255. In RTU and ASCII modes it is 1-247: `0` is broadcast and `248-255` are reserved by the
Modbus serial specification. In `rtu-pty`, `rtu-device`, `rtu-tcp`, `ascii-pty`, `ascii-device` and
`ascii-tcp` modes unit ids 0 and 248-255 are rejected at startup and by `--check`. (`ascii-udp` and
`rtu-udp` also use 1-247.) Unit ids must be unique among the devices of one endpoint; with several
endpoints the same id may be used on different ones (see [endpoints](endpoints.md)).

A device without `(modbus UNIT)`, or without any `(id ...)`, has no unit id. It builds, checks and
simulates its points (the host API, the terminal view and MQTT see them), but no Modbus endpoint can
serve it: a config whose endpoint serves such a device is rejected, and so is
`elk_device_add_endpoint()`. Add the unit id when you choose Modbus.

**(mqtt "/prefix")** is optional and only matters when the context publishes points over MQTT: the
topics of the device's points (their `(id (mqtt "/topic"))`, see [point](../points/point.md)) are
published below this prefix. The full topic of a point is

```text
broker-address:port/device-prefix/point-topic
```

The prefix is 1 to 127 bytes and may not contain the wildcards `+` or `#`.

## Errors

- `(id ...): expected (id (modbus UNIT)) or (id (modbus UNIT) (mqtt "/prefix"))`: the id form is incomplete.
- `(id ...): the id needs (modbus UNIT) or (mqtt "/prefix")`: the id form is empty; give it a part or leave it out.
- `(id (modbus ...)): expected (modbus UNIT) with a whole number between 0 and 255`: the unit id is missing or out of range.
- `(id ...): the mqtt prefix must be 1 to 127 bytes without '+' or '#'`: use a literal topic prefix.
- `devices 'A' and 'B' both use unit-id N`: give each device its own unit id.
- `device 'A': endpoint 'E' serves it, but it has no (id (modbus UNIT))`: Modbus clients address a device by its unit id, so add `(id (modbus N))`, or list other endpoints with [`(endpoints ...)`](endpoints.md).
- `device 'A': unit-id N is not valid for RTU/ASCII (allowed: 1-247; 0 is broadcast, 248-255 reserved)`: pick a unit id the serial mode allows.

## Examples

```scheme
(endpoint "ep" (address "127.0.0.1") (port 15020))
(device "boiler" (id (modbus 17)) (endpoints "ep")
  (point "temperature" (id (modbus (holding 0))) (type float32) (static 3.14) readable writable))
(device "boiler-mqtt" (id (modbus 18) (mqtt "/boiler")) (endpoints "ep")
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32) (static 3.14) readable writable))
```

The second device publishes its point at `broker-address:port/boiler/temperature`.

## See also

- [point](../points/point.md)
- [point id](../points/id.md)
- [any-unit](any-unit.md)
- [endpoints](endpoints.md)
- [mode](../endpoint/transport.md)
- [broadcast-execute](../endpoint/broadcast-execute.md)
