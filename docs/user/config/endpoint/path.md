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

- `endpoint: (path ...) is required in rtu-device and ascii-device transports`: add `(path "PATH")`.

## Examples

```scheme
(endpoint "rtu-device" (link serial) (modbus rtu) (path "/dev/ttyUSB0") (baud 19200))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [transport](link.md)
- [baud](baud.md)
