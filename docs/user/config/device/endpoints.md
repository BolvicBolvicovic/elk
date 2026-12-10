# `(device (endpoints ...))`

Lists the endpoints that serve the device.

## Syntax

```scheme
(endpoints "ID" ["ID" ...])
```

## Default

With a single `(endpoint ...)` every device belongs to it. With several, the key is
required. With no `(endpoint ...)` form at all, the device is only simulated.

## Valid in

- `(device ...)`

## Behaviour

Each `ID` is the name of an [endpoint](../endpoint/endpoint.md) of the file. A device may list up to 8
endpoints and then answers on all of them with the same registers, faults and machines. An endpoint
only answers the units of the devices that list it: another endpoint's unit gets the unknown-unit
answer of that transport. Unit ids have to be unique per endpoint, not per file, so two devices can
both be unit 1 when they belong to different endpoints. At most one device of the file can set
[any-unit](any-unit.md).

Each endpoint needs at least one device. A device is simulated once, even when several endpoints
reach it.

## Errors

- `device 'A' is not assigned to an endpoint; add (endpoints "ID" ...)`: the file has several endpoints, so every device must list its endpoints.
- `device 'A': (endpoints ...) names 'X', but no (endpoint "X") exists`: fix the name or add the endpoint.
- `device 'A': endpoints is given more than once`: keep one `(endpoints ...)` entry.
- `device 'A': endpoint 'X' is listed twice`: list each endpoint once.
- `endpoints: expected (endpoints "ID" ...) with at least one endpoint id`: add at least one id.
- `endpoint 'X' serves no device; add (endpoints "X") to a device`: assign a device or remove the endpoint.
- `devices 'A' and 'B' both use unit-id N`: two devices of the same endpoint need different unit ids.

## Examples

```scheme
(endpoint "tcp" (transport tcp) (port 1502))
(endpoint "rtu" (transport rtu-tcp) (port 1503))
(device "device-1" (id (modbus 1)) (endpoints "tcp" "rtu") (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
(device "device-2" (id (modbus 2)) (endpoints "rtu") (point "holding-2" (id (modbus (holding 0))) readable writable (static 2)))
```

Unit 1 answers on both ports; unit 2 only on 1503.

## See also

- [endpoint](../endpoint/endpoint.md)
- [id](id.md)
- [server-id](server-id.md): the unrelated FC 17 Report Server ID byte
