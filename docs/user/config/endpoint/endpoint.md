# `(endpoint ...)`

Selects the transport and the listen, serial, timing, TLS and HTTP options of one endpoint; repeat it, with an `(id ...)` each, to run several endpoints from one file.

## Syntax

```scheme
(endpoint (mode NAME) [(port N)] [(address "ADDR")] [(seed N)] ...)
```

## Default

If the form is omitted: `(endpoint (mode tcp) (port 1502) (address "127.0.0.1"))`.

## Valid in

- top level, once for a single endpoint, up to 8 times with an [id](id.md) each

## Behaviour

Only the keys listed for the selected mode are accepted. `mode` is allowed in every mode; a key that
is present but not allowed is rejected at load time, even if its value would be the default (for
example `(stop-bits 1)` in `tcp` mode). With several endpoints the devices choose theirs with
[endpoints](../device/endpoints.md); without an `(endpoint ...)` form there is one default endpoint.

## Errors

- `too many (endpoint ...) forms (max 8)`: a file holds at most 8 endpoints.
- `endpoint N has no (id "NAME"); every endpoint needs one when the file has several`: name every endpoint with [id](id.md).
- `endpoint: parity is not valid in tcp mode`: the entry is not allowed by the selected mode; move it to a mode that supports it or remove it.

## Examples

```scheme
(endpoint (mode tcp) (port 1502) (address "127.0.0.1") (seed 1))
(device (unit-id 1) (holding 0 (static 1)))
```

## See also

- [mode](mode.md)
- [port](port.md)
- [address](address.md)
- [id](id.md)
- [fault](fault.md)
