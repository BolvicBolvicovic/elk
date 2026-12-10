# `(endpoint (fault (kind restart)))`

Restarts the endpoint itself: it closes every connection and its listener, socket or line, stays down for a while and opens again, while the devices keep their state.

## Syntax

```scheme
(fault (kind restart) [(delay-ms N)] [(percent N)] [(schedule (step (after-ms N) (count N)) ...)])
```

## Default

`percent 100`, `delay-ms 0`

## Valid in

- `(endpoint ...)`, one per endpoint
- every transport

## Behaviour

Like the other [endpoint faults](fault.md) it is decided once per reply frame, after the device faults were applied
and the frame hook saw the frame. When it fires:

- the reply that triggered it is not written, as if the power failed before the answer left;
- every connection of the endpoint is closed (the [connection hook](../../library/library-hooks.md) reports
  `ELK_CLOSE_RESTART_FAULT`), with its partial frames, queued replies and requests a [gateway](../device/gateway.md) device
  had sent to its remote;
- the endpoint's own link goes down, depending on the transport:
  - `tcp` (with or without TLS), `rtu-tcp` and `ascii-tcp`: the listener is closed, so a client that connects meanwhile is
    refused;
  - `udp`, `rtu-udp` and `ascii-udp`: the socket is closed, so datagrams sent meanwhile are lost, and replies still
    waiting for their delay are forgotten;
  - `rtu` and `ascii` (a serial device, a PTY or a host file descriptor): the line stays open, because a PTY would come
    back under another name and a host descriptor belongs to the host, but it goes silent: what arrives while it is down is
    read and thrown away, and no reply is written;
- after `delay-ms` milliseconds (the down time) (0 to 60000) it opens again on the same address, port and device with the same options
  (the TLS settings are kept), and serves the next request. With the default `delay-ms 0` that happens at the next step of the
  endpoint, so a client that reconnects at once is served. The wait is part of the endpoint's wait deadline: nothing sleeps
  and the other endpoints keep running.

If a listener or socket cannot be opened again (another process took the port), the endpoint logs a warning, stays down and
tries again every 500 ms until it succeeds or the endpoint is closed. `GET /api/endpoint/faults` shows `down` while it is
down and `reopen_failures`, the number of failed attempts. A serial line has nothing to open again, so it cannot fail.

The devices are untouched: points, machines, schedules, [device faults](../faults/fault.md) and counters keep their
values, and a value a client wrote before the restart is read back after it. This is what separates it from the device
[`restart`](../faults/restart.md) fault, a power cycle of one device model that resets its points and machines while the
connection stays up. Use the device fault to test how a client copes with a device that lost its state, and this one to test
how it copes with a server that went away and came back.

When several kinds fire for the same reply, `restart` wins over `disconnect`, `drop`, `delay` and `corrupt`. Every restart
is counted in [`elk_endpoint_faults_total`](../../observability/metrics/elk-endpoint-faults-total.md)`{kind="restart"}`.
`percent` and `schedule` count replies, as for the other endpoint faults; `percent 100` restarts at every reply, so the
client never gets an answer: use a schedule or a lower percent.

## Errors

- `delay-ms is only valid for kind delay and restart`: remove `(delay-ms ...)` from the other kinds.
- `delay-ms is only valid for the restart of an endpoint`: a `restart` inside a `(device ...)` has no down time; it resets the device and nothing goes down.
- `must be between 0 and 60000`: `delay-ms` is in milliseconds, at most one minute.
- `endpoint already has a (fault (kind restart) ...); only one is allowed per kind`: an endpoint has at most one restart.

## Examples

```scheme
(endpoint "tcp" (transport tcp) (port 1502)
  (fault (kind restart) (delay-ms 2000)            ; one restart after 30 s: the server is gone for 2 s
    (schedule (step (after-ms 30000) (count 1)))))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [fault](fault.md)
- [restart](../faults/restart.md) (the device fault)
- [Endpoint faults in C](../../library/library-endpoint-faults.md)
- [Set a fault](../../observability/api/api-set-fault.md) over HTTP, on `/api/endpoint/faults/restart`
