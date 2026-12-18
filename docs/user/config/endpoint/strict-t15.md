# `(modbus rtu (strict-t15 ...))`

Turns on a best-effort t1.5 discard heuristic for RTU byte streams.

## Syntax

```scheme
(modbus rtu ... (strict-t15 on|off))
```

A setting of the RTU framing: it is written inside the `modbus` form of the endpoint, see [link and framing](link.md).

## Default

`off`

## Valid in

- `rtu-pty`
- `rtu-device`

## Behaviour

Opt-in, in baud-derived auto mode only. [char-timing](char-timing.md) replaces it with real
character-level timing and wins when both are set. It is never applied to RTU-over-TCP, because TCP `read()`
boundaries do not reflect UART character timing.

## Examples

```scheme
(endpoint "rtu-pty" (link pty) (modbus rtu (strict-t15 on)) (baud 9600))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [baud](baud.md)
- [char-timing](char-timing.md)
- [serial framing](framing.md)
