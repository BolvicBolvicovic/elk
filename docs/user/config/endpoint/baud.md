# `(endpoint (baud ...))` and `(modbus rtu (baud ...))`

Sets the serial speed, from which RTU derives its frame timing.

## Syntax

```scheme
(baud N)
(modbus rtu ... (baud N))
```

On a `pty` or `serial` link `baud` is the speed of the line and a key of the endpoint. On a TCP link there is no line: it is the speed RTU timing is derived from, and it is written inside `(modbus rtu ...)`.

## Default

`0` (unknown)

## Valid in

- `(link pty)` and `(link serial)`, with RTU or ASCII framing
- `(link tcp)` with `(modbus rtu ...)`, inside the `modbus` form

## Behaviour

`N` is a standard termios baud rate (for example 9600, 19200, 38400, 115200). RTU derives t3.5
timing from it; in the ASCII transports it only sets the serial line or PTY speed. If `baud` is omitted the
tty's current rate is used where there is one. See [serial framing](framing.md).

## Examples

```scheme
(endpoint "rtu-pty" (link pty) (modbus rtu) (baud 19200))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [frame-gap-ms](frame-gap-ms.md)
- [strict-t15](strict-t15.md)
- [char-timing](char-timing.md)
