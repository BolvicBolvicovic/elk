# Putting a real PLC behind your simulated device from C and Python

In this chapter we declare a remote, and our devices become the slave side of a chain: our tests talk to the context, and the context talks to a real PLC.

A *remote* is a PLC that a context is the master of. A config reaches it from point actions and machines with `remote-write` and `remote-read`, and looks at it with `remote-ok?` and `remote-age-ms` (see [Remotes](../config/remote/index.md) for the statements). A program does the same with @ref elk_remote_write "elk_remote_write()", @ref elk_remote_read "elk_remote_read()" and @ref elk_remote_info "elk_remote_info()"; in Python these are \ref elk::core::Context::remote_write "Context.remote_write()", \ref elk::core::Context::remote_read "Context.remote_read()" and \ref elk::core::Context::remote "Context.remote()".

We declare a remote in a config file with a `(remote ...)` form, or in code with @ref elk_add_remote "elk_add_remote()" (\ref elk::core::Context::add_remote "Context.add_remote()" in Python, or `BuildDesc.remotes`). Both give the same thing.

@ref elk_remove_remote "elk_remove_remote()" (\ref elk::core::Context::remove_remote "Context.remove_remote()") closes a remote again. It fails while a device still uses the remote, as its gateway or in a machine, point action or custom fault of a config, so we remove that device first. Requests waiting for the remote are dropped, a gateway request in flight is answered with exception 0x0A, and the other remotes keep their order.

## Declare a remote

```c
elk_client_options_t o = { 0 };
o.link.tcp.address    = "192.168.1.20";   /* an IP address: a name would be resolved while the servers wait */
o.link.tcp.port       = 502;
o.timeout_ms = 500;

if (elk_add_remote(ctx, "plc", &o, &ELK_MODBUS_UNIT(1)) != ELK_OK)    /* unit id 1 */
	fprintf(stderr, "remote: %s\n", elk_last_error(ctx));
```

```python
ctx.add_remote("plc", address="192.168.1.20", port=502, unit=1, timeout_ms=500)   # an IP address, as in C
```

The options are those of a [client](library-client.md) (in Python a `ClientOptions`, or its fields as keywords), TLS and serial lines included. Nothing is connected yet: the remote connects on its first request, and reconnects by itself after a failure. A context holds up to @ref ELK_MAX_REMOTES remotes, and they live until @ref elk_destroy "elk_destroy()".

We declare the remote before we load a config that uses it. The actions of the file are checked against the remotes the context already has, and against those the file declares itself. A file may not declare a name the context has.

## An MQTT broker is a remote too

`ELK_FRAMING_MQTT` (on a TCP link) makes the remote a publisher instead of a Modbus client (the config's [`(remote (mqtt))`](../config/remote/mqtt.md)). The context connects to the broker, and pushes the points that have a device prefix (an MQTT id set with @ref elk_set_ids "elk_set_ids()") and an MQTT id whenever their value changes. With `link.tcp.tls.enabled` the broker connection is TLS, with the client's `tls` settings (port 0 means 8883): the CA, a client certificate, `server_name` and `insecure`; a build without TLS fails with `ELK_ERR_UNSUPPORTED`, and files that do not load fail the add.

It takes no Modbus client options (no unit, timeout, TLS or serial line), so we set only `address` and `port`:

With `mqtt.subscribe` (Python `subscribe=True`) the publisher also takes commands published at `<topic of a point>/set`, as the [config key](../config/remote/mqtt.md) `subscribe` does.

```c
elk_client_options_t o = { 0 };
o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MQTT;
o.link.tcp.address = "127.0.0.1";
o.link.tcp.port    = 1883;

if (elk_add_remote(ctx, "broker", &o, NULL) != ELK_OK)
	fprintf(stderr, "remote: %s\n", elk_last_error(ctx));

elk_set_ids(ctx, device, NULL, &ELK_MQTT("/boiler"), 1, ELK_IDS_MERGE);
/* A point with ELK_MQTT("/temperature") among its ids is published at
 * 127.0.0.1:1883/boiler/temperature when it changes (and once when the broker accepts
 * the connection). */
```

```python
ctx.add_remote("broker", framing="mqtt", address="127.0.0.1", port=1883)   # tls=True: 8883, with the tls_* settings of the client
dev = ctx.add_device(1)
dev.set_mqtt_prefix("/boiler")
dev.add_point("temperature", type="f32", value=3.14, modbus=("holding", 0),
              mqtt="/temperature")     # published at 127.0.0.1:1883/boiler/temperature
```

`elk_remote_write()` and `elk_remote_read()` reach a topic of that broker when the target is an MQTT id and a type, as [`remote-write`](../config/remote/remote-write.md) and [`remote-read`](../config/remote/remote-read.md) do in a config; in Python `ctx.remote_write("broker", mqtt="plant/speed", value=7)` and `ctx.remote_read("broker", mqtt="plant/level", device=dev, point="level")`.

## It runs inside your step loop

In Python, `ctx.serve(...).start()` runs the endpoint's loop in a background thread, and the rest of this section applies unchanged. Requests are queued (16 per remote), sent one at a time and completed while the context waits. Four calls drive them:

- @ref elk_step "elk_step()";
- @ref elk_run "elk_run()";
- @ref elk_step "elk_step()";
- the descriptors of @ref elk_poll_fds "elk_poll_fds()", whose table includes the sockets of the requests in flight.

Nothing blocks a server, however slow or dead the PLC is. A program that waits on its own loop with `elk_poll_fds()` wakes when a reply arrives. A program that never steps the context never talks to the PLC.

## Queue requests from your code

Here is a point callback that forwards a coil to the PLC:

```c
/* The on_write callback of the coil: a client switches coil 0 on, the PLC gets holding 5 = 1,
 * and holding 7 of this device receives input 3 of the PLC when its reply arrives. */
static uint8_t
forward(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	(void)user;
	elk_target_t setpoint = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 5), .type = ELK_TYPE_U16 };
	elk_target_t level    = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 3),   .type = ELK_TYPE_U16 };
	elk_value_t  one      = ELK_U16(1);

	if (!access->payload.table.values[0])		/* the coil was switched off */
		return 0;
	if (elk_remote_write(ctx, "plc", &setpoint, &one) != ELK_OK ||
	    elk_remote_read(ctx, "plc", &level, device, "holding-7") != ELK_OK)
		fprintf(stderr, "remote: %s\n", elk_last_error(ctx));
	return 0;
}
```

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

In C the callback is registered with a hook:

```c
elk_set_hook(ctx, &(elk_hook_t){ .device = "main", .point = "coil-0",
			       .phase = ELK_HOOK_AFTER_WRITE, .fn = forward });
```

This is the `on-write` action of the [Remotes](../config/remote/index.md) example, written as a [point callback](library-hooks.md#per-point-callbacks). Both calls name the point on the PLC with an @ref elk_target_t (the table, the address and the encoding, as for [elk_client_read()](library-client.md#reading-and-writing-one-point)).

@ref elk_remote_write "elk_remote_write()" queues a write of one value. It sends:

- a coil, as FC 05;
- a 16-bit register, as FC 06;
- a 32- or 64-bit register type, as FC 16 of 2 or 4 registers, laid out by the type and the orders.

The value is an @ref elk_value_t of the type of the target, and nothing is converted. A remote carries numbers as doubles, so a 64-bit integer above 2^53 is refused, and a string cannot be sent.

@ref elk_remote_read "elk_remote_read()" queues a read of one value. It decodes the registers with the type and the orders of the target, and stores the reply in a point of a device of the context, named by its last argument: a bit into a coil or discrete input, a register into a register. The store works like a host write, so the point freezes as after a client write, and no hook or point callback runs.

A target without a `device` uses the remote's own unit id; `device` is `ELK_MODBUS_UNIT(1-247)` to ask another one.

In Python `remote_write()` takes the table, the address and the value, with `type=`, `word_order=` and `byte_order=` for the wider types, and `unit=` for another unit behind the same connection; a write must fit the type exactly, as for `Client.write()`. Neither call waits for the PLC, so both are safe in a hook or callback. They fail with `ELK_ERR_INVALID` (`ElkError` in Python) for an unknown remote, a bad argument or a full queue. In the last case the request is dropped and counted.

## Read its state

```c
elk_remote_info_t info;

if (elk_remote_info(ctx, "plc", &info) == ELK_OK)
	printf("%s %s: %s, sent %llu, failed %llu, dropped %llu\n", info.name, info.address,
	       info.ok ? "up" : "down", (unsigned long long)info.sent,
	       (unsigned long long)info.failed, (unsigned long long)info.dropped);
```

```python
info = ctx.remote("plc")
print(info.ok, info.age_ms, info.sent, info.replied, info.failed, info.dropped, info.last_error)
for r in ctx.remotes:           # in declaration order
    print(r.name, r.endpoint)
```

In Python `RemoteInfo` is a snapshot, and `age_ms` is None before the first reply.

@ref elk_list "elk_list()" with `ELK_OBJECT_REMOTE` names the remotes in declaration order, and `elk_remote_info()` reads each by name. The same numbers are on `/metrics` and `GET /api/remotes` when the HTTP endpoint is on.

## Health of endpoints and remotes

```c
const char* names[ELK_MAX_ENDPOINTS + ELK_MAX_REMOTES];
elk_list_t list;
elk_health_t h;

for (elk_object_kind_t kind = ELK_OBJECT_ENDPOINT; kind <= ELK_OBJECT_REMOTE; kind++)
{
	list = (elk_list_t){ .names = names, .capacity = ELK_MAX_ENDPOINTS + ELK_MAX_REMOTES };
	elk_list(ctx, kind, NULL, &list);
	for (size_t i = 0; i < list.count; i++)
	{
		elk_health(ctx, kind, names[i], &h);
		printf("%s %s: %s for %llu ms%s%s\n", kind == ELK_OBJECT_ENDPOINT ? "endpoint" : "remote",
		       h.name, STATE_NAMES[h.state], (unsigned long long)h.since_ms,
		       h.detail[0] ? ": " : "", h.detail);
	}
}
```

```python
for h in ctx.health():          # endpoints first, then remotes
    print(h.kind, h.name, h.state.name, h.since_ms, h.changes, h.detail)
```

@ref elk_health "elk_health()" reads where one endpoint or remote is, by name. The state is one of these:

- `ELK_STATE_UP`: an endpoint serves, or a remote's last request got a reply, or the broker accepted the MQTT session.
- `ELK_STATE_DOWN`: an endpoint held closed by a [restart fault](../config/faults/restart.md), or a remote whose last request failed or whose broker connection was lost. The reason is in `detail`.
- `ELK_STATE_STOPPED`: an endpoint that was stopped.
- `ELK_STATE_STARTING`: nothing seen yet, such as a remote nobody asked or a broker not reached.

`since_ms` is the time in that state, and `changes` counts the transitions. So a test that pulls one link sees that object go down while the others stay up.

The state is noted on every step of the context and at the call. A change shorter than one step can therefore be missed, and a remote that is never asked anything stays `ELK_STATE_STARTING`. @ref ELK_STATES "ELK_STATES" lists the states with their names, so a program makes its own name table from it:

```c
#define STATE_NAME(constant, text) [constant] = text,
static const char* const STATE_NAMES[] = { ELK_STATES(STATE_NAME) };
```

### Hearing about a change

```c
static void
on_state(void* user, const elk_state_change_t* c)
{
	(void)user;
	printf("%s %s: %s -> %s %s\n", c->kind == ELK_OBJECT_ENDPOINT ? "endpoint" : "remote", c->name,
	       STATE_NAMES[c->from], STATE_NAMES[c->to], c->detail);
}

elk_set_state_hook(ctx, on_state, NULL);
```

```python
ctx.set_state_hook(lambda c: print(c.kind, c.name, c.previous.name, "->", c.state.name, c.detail))
```

```text
remote plc: starting -> down connect 127.0.0.1:1502: Connection refused
```

@ref elk_set_state_hook "elk_set_state_hook()" calls your function once for every change of every endpoint and remote, the first one (leaving `ELK_STATE_STARTING`) included, so you need not poll. A context has one hook.

The hook runs with the context lock held, on the thread that noticed the change, so it must not block or step, close or remove an endpoint or a remote. A change is noticed when the context steps or when you call `elk_health()`; `elk_stop_endpoint()` only sets a flag, so the stop shows on the next step. Changes before you installed the hook are not reported: read them with `elk_health()`.

## Where next

A remote is the client side of a server. The pages below cover its config form, the client calls it is built on, and the same chapter in Python.

- [Remotes](../config/remote/index.md) lists the options and the statements of a config.
- [Reading and writing a Modbus server](library-client.md) shows the client calls that a remote makes for you.
- \ref core.py "Python API reference"
