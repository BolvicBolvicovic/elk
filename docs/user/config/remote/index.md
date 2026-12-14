# Remotes

A remote is an outbound connection of elk: a real PLC that elk is the master of, or an MQTT
broker that receives the values of the simulated points. Type in the box to narrow the list.

```scheme
(remote "plc" (transport tcp) (address "192.168.1.20") (port 502) (unit-id 1) (timeout-ms 500))

(device "device-1" (id (modbus 1))
  (point "start" (id (modbus (coil 0))) readable writable (static #f)
    (on-write (when self
                (remote-write "plc" (holding 5) 1)                    ; sent, not awaited
                (remote-read  "plc" (input 3) (into (holding 7))))))  ; (holding 7) is updated when the reply arrives
  (point "plc-input" (id (modbus (holding 7))) readable writable (static 0)))
```

With a Modbus remote your tests talk to elk as they would to any simulated slave; elk, in turn,
writes to and reads from the PLC behind it, so you can see how the PLC behaves when its master
misbehaves: a device that stops answering, answers late, or reports nonsense (tests, then elk, then
the PLC, then its sensors).

With `(transport mqtt)` the remote is a publisher instead: elk connects to a broker and publishes each
point whose `(id ...)` has an `(mqtt ...)` topic when its value changes, see [MQTT publication](mqtt.md).

A [`(remote ...)`](remote.md) form declares the Modbus PLC with the options of a client. Point
[actions](../actions/index.md) and [machines](../machines/index.md) then use four things:
[`remote-write`](remote-write.md) and [`remote-read`](remote-read.md) are statements,
[`remote-ok?`](remote-ok.md) and [`remote-age-ms`](remote-age-ms.md) are expressions that tell the logic
whether the PLC is alive. A C or Python program queues the same requests from its own code, a hook or point callback
included, with `elk_remote_write()` / `elk_remote_read()` (Python `Context.remote_write()` /
`Context.remote_read()`), and reads the state with `elk_remote_info()`: see
[C](../../library/library-remotes.md) and [Python](../../python/python-remotes.md).

A whole device can also be a *gateway* to a Modbus remote, which forwards every request of every function code
without a statement per point: see [`(gateway ...)`](../device/gateway.md) for the config and
[gateway devices](../../library/library-device.md#gateway-devices) for C and Python.

## It never blocks the server

Actions run inside the server step, while the context lock is held, so a call that waited for the PLC
would freeze every server, connection and HTTP endpoint of the context. Remote calls therefore only
queue a request and return at once:

- Each remote keeps a queue of 16 requests, allocated when the config is loaded. The requests of a
  remote are sent one at a time, in order, on a connection the remote opens by itself the first time it is
  needed and reopens after a failure.
- The sockets of the requests in flight are part of the wait of the servers, so a reply wakes the loop
  at once and is stored in its destination (the `into` point or variable) on that step.
- When the queue is full the new request is dropped, counted (`dropped`) and logged once.
- Each attempt has the `timeout-ms` of the remote; a timed-out request is repeated `retries` times,
  and the next request starts after it. A PLC that is unplugged or silent therefore costs the slave
  side nothing but a growing queue.
- A host name would be resolved while the servers wait, so network remotes need an IP address as
  `address`.

The slave side is unchanged by all this: every [fault](../faults/index.md) of a device still applies
to the requests of your tests, and none applies to the requests elk makes to the PLC.

## What the logic sees

`(remote-ok? "plc")` is true while the last request got a reply (a Modbus exception reply counts: the PLC
answered); it is false before the first request and after a timeout or a connection error.
`(remote-age-ms "plc")` is the time since that reply, and 4294967295 before the first one, so
`(> (remote-age-ms "plc") 2000)` is also true for a PLC that never answered.

The same state is on `/metrics` ([`elk_remote_up`](../../observability/metrics/elk-remote-up.md)
and its siblings), on [`GET /api/remotes`](../../observability/api/api-list-remotes.md), in
`elk --check=verbose`, and for the library in
[C](../../library/library-remotes.md) and [Python](../../python/python-remotes.md).

## Limits

- Eight remotes per context and 16 queued requests per remote.
- One coil or one register per request: `remote-write` uses function code 05 or 06 and `remote-read`
  01, 02, 03 or 04 for a count of 1.
- A read delivers 0 to 65535 for a register (a signed 16-bit point stores it as the point's type) and a
  boolean for a coil or a discrete input.
- A machine calls its remote statements on every tick, and it ticks on every step of the loop (about every
  10 ms while the context has devices, see [How elk runs](../../explanation/how-elk-runs.md)), whether or
  not a client is connected. Guard them with `when` and a variable so one is queued only when needed.
- Remote statements in [point actions](../actions/index.md) and in a machine's
  [`on-write`](../machines/on-write.md) handlers run only for Modbus client requests, not for host reads and
  writes (library, control API, web UI). A program's own `elk_remote_write()` and
  `elk_remote_read()` calls are queued whenever it makes them.

## See also

- [point actions](../actions/index.md)
- [machines](../machines/index.md)
- [`remote-plc.scm`](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/remote-plc.scm), a profile that fronts a PLC
