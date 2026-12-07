# `(device (gateway ...))`

Makes the device a transparent gateway: every request it receives is forwarded to a [remote](../remote/index.md), a real PLC, and the PLC's reply goes back to the client.

## Syntax

```scheme
(gateway "REMOTE")
(gateway "REMOTE" (unit-id N))
```

## Default

none: a device serves its own points.

## Valid in

- `(device ...)`

## Behaviour

`REMOTE` is the name of a `(remote ...)` of the file, or of a remote the context already has (declared
with `elk_context_add_remote()`). Remotes are read before devices, so the `(remote ...)` may be
written after the device.

Every request of the device, whatever its function code (user-defined codes, FC 08 and FC 2B
included), is sent as is to the PLC, and the PLC's reply, normal or exception, is sent back to the client. No
statement per point is needed.

- `(unit-id N)` is the unit id sent to the PLC, 0-255. `0`, or leaving it out, sends the unit id of each
  client request.
- A PLC that does not answer within the remote's `timeout-ms` (after its `retries`) gives exception 0B
  (gateway target failed to respond); a connection, I/O or malformed-reply failure gives 0A (gateway path
  unavailable); a full remote queue (16 requests, shared with [actions](../actions/index.md)) gives 06
  (endpoint device busy).
- The [faults](../faults/index.md) of the device apply to the forwarded reply as to a local one. The request is always forwarded, and a
  delay counts from the moment the PLC's reply arrived.
- A gateway device has no points, machines or function codes, and the order of the items does not matter.
  `name`, `unit-id`, `any-unit`, `endpoints`, `note` and faults stay valid.
- The server never blocks, in every mode: a connection waits for its forwarded reply before its next
  request is read, a serial line ignores frames while one request is upstream (a broadcast is not
  forwarded), and a datagram endpoint keeps up to 8 forwarded requests at once (a ninth gets exception 06).
  See [gateway devices](../../library/library-device.md#gateway-devices).
- `elk --check=verbose` lists it as `gateway to remote 'NAME'`.

## Errors

- `device 'NAME': gateway names unknown remote 'R'; declare it with (remote "R" ...)`: write a `(remote "R" ...)` form or fix the name.
- `(gateway ...): expected (gateway "REMOTE") or (gateway "REMOTE" (unit-id N))`: the remote is a quoted string.
- `(unit-id N): must be between 0 and 255`: the upstream unit id is out of range.
- `gateway: unknown option 'X'. Allowed: unit-id`: only `unit-id` is accepted.
- `device 'NAME': gateway is given more than once`: a device forwards to one remote.
- `device 'NAME': a gateway device forwards everything, so it cannot also have points, machines or function codes`: remove them or the gateway.

## Examples

```scheme
(remote "plc" (address "127.0.0.1") (port 1503) (unit-id 1) (timeout-ms 500))
(endpoint (mode tcp) (port 1502))
(device (name "front") (unit-id 5) (gateway "plc" (unit-id 1)))
```

Clients that talk to unit 5 on port 1502 are served by unit 1 of the PLC on port 1503, for every function code.

## See also

- [remotes](../remote/index.md)
- [gateway devices in C and Python](../../library/library-device.md#gateway-devices)
- [unit-id](unit-id.md)
- [`gateway.scm`](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/gateway.scm)
