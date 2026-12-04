# Putting a real PLC behind your simulated device from Python

Declare a remote on a context and the devices that context serves can write to and read from a real PLC.

A *remote* is a PLC that a context is the master of; point actions and machines of a config use it with `remote-write`, `remote-read`, `remote-ok?` and `remote-age-ms` (see [Remotes](../config/remote/index.md)), and a script with \ref mogbus::core::Context::remote_write "Context.remote_write()", \ref mogbus::core::Context::remote_read "Context.remote_read()" and \ref mogbus::core::Context::remote "Context.remote()". \ref mogbus::core::Context::add_remote "Context.add_remote()" takes the arguments of a [Client](python-client.md) plus a name; it wraps the [C API](../library/library-remotes.md).

```python
import mogbus

ctx = mogbus.Context()
ctx.add_remote("plc", host="192.168.1.20", port=502, unit=1, timeout_ms=500)   # an IP address
ctx.load_config("device-with-actions.scm")        # its actions name "plc"
server = ctx.serve(mode="tcp", port=1502).start()
```

Declare the remote before you load a config that uses it. Nothing is connected until the first request, the remote reconnects by itself after a failure, and no request ever blocks a server: requests are queued (16 per remote), sent one at a time and completed while the context's servers wait.

## Queue requests from your code

```python
dev = ctx.add_device(1)
dev.add_point("coil", 0, "bool", 0)
dev.add_point("holding", 7, "u16", 0)

def forward(access):
    """A client switches coil 0 on: the PLC gets holding 5 = 1, and holding 7 receives input 3 of the PLC."""
    if access.space == mogbus.Space.COIL and access.address == 0 and access.values[0]:
        ctx.remote_write("plc", "holding", 5, 1)
        ctx.remote_read("plc", "input", 3, dev, "holding", 7)

dev.set_written_hook(forward)
```

This is the `on-write` action of the [Remotes](../config/remote/index.md) example, written as a [hook](python-hooks.md). `remote_write()` queues a write of one coil or holding register; `remote_read()` queues a read of one point and stores the reply in a point of a device of the context (a bit into a coil or discrete input, a register into a register) like a host write. `unit=` addresses another unit behind the same connection. Neither call waits for the PLC, so both are safe in a hook; they raise `MogbusError` for an unknown remote, a bad argument or a full queue.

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
