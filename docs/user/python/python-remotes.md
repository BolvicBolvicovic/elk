# Putting a real PLC behind your simulated device from Python

Declare a remote on a context and the devices that context serves can write to and read from a real PLC.

A *remote* is a PLC that a context is the master of; point actions and machines use it with `remote-write`, `remote-read`, `remote-ok?` and `remote-age-ms` (see [Remotes](../config/remote/index.md)). \ref mogbus::core::Context::add_remote "Context.add_remote()" takes the arguments of a [Client](python-client.md) plus a name; it wraps the [C API](../library/library-remotes.md).

```python
import mogbus

ctx = mogbus.Context()
ctx.add_remote("plc", host="192.168.1.20", port=502, unit=1, timeout_ms=500)   # an IP address
ctx.load_config("device-with-actions.scm")        # its actions name "plc"
server = ctx.serve(mode="tcp", port=1502).start()
```

Declare the remote before you load a config that uses it. Nothing is connected until the first request, the remote reconnects by itself after a failure, and no request ever blocks a server: requests are queued (16 per remote), sent one at a time and completed while the context's servers wait.

## Read its state

```python
info = ctx.remote("plc")
print(info.ok, info.age_ms, info.sent, info.replied, info.failed, info.dropped, info.last_error)
for r in ctx.remotes:           # in declaration order
    print(r.name, r.endpoint)
```

\ref mogbus::core::RemoteInfo "RemoteInfo" is a snapshot. `age_ms` is None before the first reply. The same numbers are on `/metrics` and `GET /api/remotes` when the HTTP endpoint is on.

## See also

- [Remotes](../config/remote/index.md)
- [Talking to a Modbus server from Python](python-client.md)
- [C](../library/library-remotes.md)
