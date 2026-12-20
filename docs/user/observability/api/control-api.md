# Runtime control API

With `(control on)` the HTTP endpoint also serves a JSON API under `/api/` that changes the running server: list the configured points, read and write registers and bits, set a point's decoded value and release it again, add or remove faults (of a device or of the server itself), change the params of point actions, and add or remove devices, points, functions, endpoints, remotes and Modbus objects (FIFOs, file records, CANopen objects).

It is off by default, and while it is off every `/api/` path answers 404.

```scheme
(endpoint "tcp" (port 1502)
  (http (port 9102) (address "127.0.0.1") (control on)))

(device "meter" (id (modbus 1)) (point "answer" (id (modbus (holding 0))) (static 42) (note "Always 42")) (point "setpoint" (id (modbus (holding 10))) (type float32) (static 21.5) (unit "C")))
```

> **Warning:** the API has no authentication. Anyone who can reach the port can change device state
> and inject faults, and the server logs a `WARN` at start to say so. Keep `address` on loopback (the
> default), or put it behind a reverse proxy or firewall that does the access control before
> exposing it.

## Security

Besides the missing authentication, `/api/` checks each request against browser attacks: the
`Host` header must name this server (loopback, the address or an
[allowed-host](../../config/endpoint/http-allowed-host.md)) or the answer is 403, and a state-changing
request with an `Origin` header must come from the same `http://host:port` with
`Content-Type: application/json`. Requests without `Origin` (curl, scripts) pass. Details are in
[Web UI](../web-ui.md#security).

## Conventions

- Requests and responses are JSON. A request body is at most 1024 bytes and must come with a
  `Content-Length`. It is a flat object with only the fields shown on the endpoint pages; any other
  key is an error.
- Everything runs on the server thread between Modbus requests, so a change is in effect for the
  very next request.
- `{space}` is `coil`, `discrete`, `input` or `holding`; `{unit}` and `{address}` are decimal.
- Errors have the form `{"error":"..."}`.
- The endpoint's limits still apply: 4 connections, 2 s per connection, one request each.
- `elk_control_requests_total{result="ok"|"error"}` counts these requests (only with control on).

## Status codes

| Status | Meaning |
|---|---|
| 200 | Done |
| 201 | Created: a device added, or assigned to an endpoint |
| 400 | Malformed JSON, an unknown or misplaced field, a missing required field, a bad number in the URL, or `count`, `space`, `from` or `limit` out of range |
| 403 | `Host` not allowed, or a cross-origin or non-JSON request with an `Origin` header (see Security) |
| 404 | Unknown path, unit, space, fault kind, or action or param, or `DELETE` of a fault that is not set |
| 405 | Wrong method for that path |
| 409 | A device, an endpoint or a remote already has that unit id or name, or the endpoint that answers was asked to remove itself |
| 413 | `Content-Length` over 1024 |
| 422 | The device refuses: undefined or out-of-range address, a point driven by a machine or by the host, a fault value out of range or invalid for this transport, a boolean action param given something other than 0 or 1, or a change the context refuses (see "Changing what runs") |

## Two ways to write

- **Raw write** (`PUT /api/devices/{unit}/{space}/{address}`) works like a client write that also
  works on every space, including the read-only ones and mapped points whose `access` refuses client writes: you
  play the physical side. A ramp or model that is written becomes static, and machine `on-write`
  handlers run.
- **Value write** (`.../value`) sets the decoded number of a point by its first address, like a
  machine output. The point stays at that value until a `DELETE` of the same path releases it or the device restarts, and Modbus writes to it
  get exception 02.

```bash
curl -s -X PUT -d '{"values":[1234]}' http://127.0.0.1:9102/api/devices/1/holding/0
curl -s http://127.0.0.1:9102/api/devices/1/holding/0?count=1
curl -s -X PUT -d '{"code":6}' http://127.0.0.1:9102/api/devices/1/faults/error
curl -s -X DELETE http://127.0.0.1:9102/api/devices/1/faults/error
curl -s -X PUT -d '{"name":"step","value":5}' http://127.0.0.1:9102/api/devices/1/actions/holding/0/read
```

## See also

- [Health, readiness and metrics endpoint](../http-endpoint.md)
- [Using the control API from Python](../../library/library-lifetimes.md#runtime-control)
- [Config reference: http](../../config/endpoint/index.md)

## Changing what runs

Besides values and faults, the API changes what the context holds: [add a device](api-add-device.md)
[remove a device](api-remove-device.md), [add a point](api-add-point.md) [remove a point](api-remove-point.md), and [list](api-list-functions.md), [add](api-add-function.md) and [remove](api-remove-function.md) functions, add or remove [endpoints](api-add-endpoint.md) and [remotes](api-add-remote.md), and [Modbus objects](api-modbus-objects.md). They go through the context the endpoint belongs to,
with its own checks, so they refuse what the library calls refuse. One rule matters: **an endpoint
serves the devices it had when it opened.** A device added now is served by an endpoint that opens
afterwards, and a device an open endpoint serves cannot be removed (422).
