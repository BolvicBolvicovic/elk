# Putting a real PLC behind your simulated device from Python

In this chapter we declare a remote on a context, and the devices that context serves can write to and read from a real PLC.

A *remote* is a PLC that a context is the master of. A config uses it from point actions and machines with `remote-write`, `remote-read`, `remote-ok?` and `remote-age-ms` (see [Remotes](../config/remote/index.md)). A script uses \ref elk::core::Context::remote_write "Context.remote_write()", \ref elk::core::Context::remote_read "Context.remote_read()" and \ref elk::core::Context::remote "Context.remote()".

\ref elk::core::Context::add_remote "Context.add_remote()" takes a name and the settings of a [Client](python-client.md), either a \ref elk::core::ClientOptions "ClientOptions" or its fields as keywords. It wraps the [C API](../library/library-remotes.md). \ref elk::core::Context::remove_remote "Context.remove_remote()" removes a remote that no device uses.

```python
import elk

config = elk.load_config("device-with-actions.scm")   # declares (remote "plc" ...), and its actions name it
ctx = elk.Context.build(config)
server = ctx.endpoints[0].start()                    # its (endpoint ...) section
```

A config declares the remotes its actions name, in the file: `(remote "plc" (address "192.168.1.20") (port 502) (unit-id 1) (timeout-ms 500))`. A script that builds in code declares them first, with `Context.add_remote()` or `BuildDesc.remotes`. A device built in code is served by an endpoint once it lists the endpoint's id (`dev.add_endpoint("main")`, then `ctx.serve(name="main", ...)`).

Nothing is connected until the first request, and the remote reconnects by itself after a failure. No request ever blocks a server: requests are queued (16 per remote), sent one at a time and completed while the context's servers wait.

## An MQTT broker is a remote too

`framing="mqtt"` makes the remote a publisher instead of a Modbus client (the config's [`(remote (mqtt))`](../config/remote/mqtt.md)). The context connects to the broker, and pushes the points that have a device prefix and an `mqtt` topic whenever their value changes.

It takes no Modbus client options (`unit`, `timeout_ms`, `retries`, `path`), so we pass `address` and `port` (defaults `127.0.0.1:1883`, or 8883 with `tls=True`). A TLS broker is `tls=True` with the `tls_ca_certificate`, `tls_certificate`, `tls_private_key`, `tls_server_name` and `tls_verify` settings of the [client](python-client.md#byte-timeout-and-tls).

```python
ctx.add_remote("broker", framing="mqtt", address="127.0.0.1", port=1883)
dev = ctx.add_device(1)
dev.set_mqtt_prefix("/boiler")
dev.add_point("temperature", type="f32", value=3.14, modbus=("holding", 0),
              mqtt="/temperature")     # published at 127.0.0.1:1883/boiler/temperature
```

## Queue requests from your code

```python
dev = ctx.add_device(1)
dev.add_point("holding", 7, "u16", 0)

def forward(access):
    """A client switches coil 0 on: the PLC gets holding 5 = 1, and holding 7 receives input 3 of the PLC."""
    if access.values[0]:
        ctx.remote_write("plc", "holding", 5, 1)
        ctx.remote_read("plc", "input", 3, dev, "holding-7")

dev.add_point("coil", 0, "bool", 0, on_write=forward)
```

This is the `on-write` action of the [Remotes](../config/remote/index.md) example, written as a [point callback](python-hooks.md#point-callbacks).

`remote_write()` queues a write of one value, and `remote_read()` a read of one. They address:

- a coil or discrete input;
- a 16-bit register by default;
- a 32- or 64-bit register with `type=` (`"u32"`, `"f32"`, `"s64"`...) and `word_order=` and `byte_order=`. A write is one function code 16 request of 2 or 4 registers.

A write must fit the type exactly, as for `Client.write()`, and a 64-bit int above 2**53 is refused. `unit=` addresses another unit behind the same connection.

`remote_read()` decodes the reply with the same type, and stores it in the point of a device of the context that its `point` argument names, like a host write: a bit into a coil or discrete input, a register into a register.

Neither call waits for the PLC, so both are safe in a hook or callback. They raise `ElkError` for an unknown remote, a bad argument or a full queue.

## Read its state

```python
info = ctx.remote("plc")
print(info.ok, info.age_ms, info.sent, info.replied, info.failed, info.dropped, info.last_error)
for r in ctx.remotes:           # in declaration order
    print(r.name, r.endpoint)
```

\ref elk::core::RemoteInfo "RemoteInfo" is a snapshot. `age_ms` is None before the first reply. The same numbers are on `/metrics` and `GET /api/remotes` when the HTTP endpoint is on.

## Health of endpoints and remotes

```python
for h in ctx.health():          # endpoints first, then remotes
    print(h.kind, h.name, h.state.name, h.since_ms, h.changes, h.detail)
```

\ref elk::core::Health "Health" is a snapshot, with a \ref elk::core::State "State":

- `UP`;
- `DOWN`: a restart fault closed the endpoint, a request of the remote failed, or its broker connection was lost. `detail` says why.
- `STOPPED`;
- `STARTING`: nothing seen yet.

A test that pulls one link sees that object go down while the others stay up. See [the C library](../library/library-remotes.md#health-of-endpoints-and-remotes) for how the state is noted.

### Hearing about a change

```python
ctx.set_state_hook(lambda c: print(c.kind, c.name, c.previous.name, "->", c.state.name, c.detail))
```

```text
remote plc starting -> down connect 127.0.0.1:1502: Connection refused
```

\ref elk::core::Context::set_state_hook "set_state_hook()" runs your callable with a \ref elk::core::StateChange "StateChange" for every change of every endpoint and remote, so you need not poll `health()`. It runs on the thread that noticed the change with the context lock held, so it must not block or step, close or remove an endpoint or a remote. See [the C library](../library/library-remotes.md#hearing-about-a-change) for when a change is noticed.

## Where next

A remote is a server your station calls out to. The config page lists its options, the client page shows the same calls made by hand, and the C chapter has the C version.

- [Remotes](../config/remote/index.md) lists the options and the statements of a config.
- [Reading and writing a Modbus server from Python](python-client.md) shows the client calls that a remote makes for you.
- [Remotes in C](../library/library-remotes.md) has the same calls in C.
