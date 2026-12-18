# `(modbus rtu (broadcast-execute ...))`

Makes unit-0 (broadcast) requests execute on every device, still without a response.

## Syntax

```scheme
(modbus rtu ... (broadcast-execute on|off))
```

A setting of the RTU framing: it is written inside the `modbus` form of the endpoint, see [link and framing](link.md).

## Default

`off`

## Valid in

- `(link pty)`, `(link serial)`, `(link tcp)` and `(link udp)` with `(modbus rtu ...)`

## Behaviour

When on, a unit-0 request executes on every configured device and produces no response. Requests that
produce no response do not consume [fault schedule](../faults/schedule.md) steps. It never applies to
MBAP/TCP or ASCII; supplying it in an ASCII or MBAP transport is a load-time error.

## Errors

- `endpoint: broadcast-execute is not valid for transport ascii-pty (ASCII never executes unit-0 broadcasts)`: ASCII never executes broadcasts; remove the entry.

## Examples

```scheme
(endpoint "rtu-tcp" (modbus rtu (broadcast-execute on)))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [transport](link.md)
- [id](../device/id.md)
