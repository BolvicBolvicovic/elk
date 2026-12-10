# `(endpoint (path ...))`

Names the existing byte-stream device that the `rtu-device` and `ascii-device` modes serve.

## Syntax

```scheme
(path "PATH")
```

## Default

none

## Valid in

- `rtu-device` (required)
- `ascii-device` (required)

## Behaviour

The path is opened with `O_NONBLOCK`. Any other transport forbids `path`; the PTY transports create their own
device and print its slave path at startup.

## Errors

- `endpoint: (path ...) is required in rtu-device and ascii-device modes`: add `(path "PATH")`.

## Examples

```scheme
(endpoint "rtu-device" (transport rtu-device) (path "/dev/ttyUSB0") (baud 19200))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [transport](transport.md)
- [baud](baud.md)
