# `(endpoint (baud ...))`

Sets the serial speed, from which RTU derives its frame timing.

## Syntax

```scheme
(baud N)
```

## Default

`0` (unknown)

## Valid in

- `rtu-pty`
- `rtu-device`
- `rtu-tcp`
- `ascii-pty`
- `ascii-device`

## Behaviour

`N` is a standard termios baud rate (for example 9600, 19200, 38400, 115200). RTU derives t3.5
timing from it; in the ASCII transports it only sets the serial line or PTY speed. If `baud` is omitted the
tty's current rate is used where there is one. See [serial framing](framing.md).

## Examples

```scheme
(endpoint "rtu-pty" (transport rtu-pty) (baud 19200))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [frame-gap-ms](frame-gap-ms.md)
- [strict-t15](strict-t15.md)
- [char-timing](char-timing.md)
