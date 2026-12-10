# `(device (server-id-additional-data ...))`

Sets the Additional Data returned by Report Server ID (0x11).

## Syntax

```scheme
(server-id-additional-data "HEXBYTES")
```

## Default

`""` (none)

## Valid in

- `(device ...)`

## Behaviour

An even-length hex string of 0-249 bytes; the empty string is allowed.

## Examples

```scheme
(device "device-1" (id (modbus 1)) (server-id-additional-data "0102AA") (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [server-id](server-id.md)
