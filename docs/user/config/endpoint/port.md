# `(endpoint (port ...))`

Sets the TCP or UDP port the endpoint listens on.

## Syntax

```scheme
(port N)
```

## Default

`1502`, or `802` when `(tls ...)` is present

## Valid in

- `tcp`
- `rtu-tcp`
- `ascii-tcp`
- `udp`
- `ascii-udp`
- `rtu-udp`

## Behaviour

`N` is 1-65535. When [`(http ...)`](http.md) is on in a TCP transport, its port must differ from this one.

## Examples

```scheme
(endpoint "tcp" (transport tcp) (port 5020))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [address](address.md)
- [tls](tls.md)
