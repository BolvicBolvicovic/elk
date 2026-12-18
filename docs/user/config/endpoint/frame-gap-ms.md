# `(modbus rtu (frame-gap-ms ...))`

Overrides the RTU inter-frame silence, in milliseconds.

## Syntax

```scheme
(modbus rtu ... (frame-gap-ms N))
```

A setting of the RTU framing: it is written inside the `modbus` form of the endpoint, see [link and framing](link.md).

## Default

`0` (auto)

## Valid in

- `(link pty)`, `(link serial)` and `(link tcp)` with `(modbus rtu ...)`

## Behaviour

`N` is 1-60000. It takes precedence over the baud-derived t3.5 timing. If it is omitted and the baud
is unknown, RTU falls back to 20 ms.

## Examples

```scheme
(endpoint "rtu-pty" (link pty) (modbus rtu (frame-gap-ms 20)))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [baud](baud.md)
- [char-timing](char-timing.md)
- [serial framing](framing.md)
