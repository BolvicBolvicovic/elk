# `(endpoint (frame-gap-ms ...))`

Overrides the RTU inter-frame silence, in milliseconds.

## Syntax

```scheme
(frame-gap-ms N)
```

## Default

`0` (auto)

## Valid in

- `rtu-pty`
- `rtu-device`
- `rtu-tcp`

## Behaviour

`N` is 1-60000. It takes precedence over the baud-derived t3.5 timing. If it is omitted and the baud
is unknown, RTU falls back to 20 ms.

## Examples

```scheme
(endpoint "rtu-pty" (transport rtu-pty) (frame-gap-ms 20))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [baud](baud.md)
- [char-timing](char-timing.md)
- [serial framing](framing.md)
