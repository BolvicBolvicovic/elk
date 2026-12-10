# `(device (server-id ...))`

Sets the Server ID byte returned by Report Server ID (0x11).

## Syntax

```scheme
(server-id N)
```

## Default

`0`

## Valid in

- `(device ...)`

## Behaviour

`N` is 0-255.

## Examples

```scheme
(device "device-1" (id (modbus 1)) (server-id 42) (run-indicator 255) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [run-indicator](run-indicator.md)
- [server-id-additional-data](server-id-additional-data.md)
