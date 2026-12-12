# Putting a real PLC behind your simulated device from C

Declare a remote and your devices become the slave side of a chain: your tests talk to the context, the context talks to a real PLC.

A *remote* is a PLC that a context is the master of: point actions and machines of a config write to it with `remote-write`, read it with `remote-read`, and look at `remote-ok?` and `remote-age-ms` (see [Remotes](../config/remote/index.md) for the statements); your program does the same with @ref elk_remote_write "elk_remote_write()", @ref elk_remote_read "elk_remote_read()" and @ref elk_remote_info "elk_remote_info()". A remote is declared in a config file with a `(remote ...)` form or in code with @ref elk_context_add_remote "elk_context_add_remote()"; both give the same thing. @ref elk_remove_remote "elk_remove_remote()" closes it again: it fails while a device still uses the remote (as its gateway, or in a machine, point action or custom fault of a config), so remove that device first. Requests waiting for the remote are dropped, a gateway request in flight is answered with exception 0x0A, and the other remotes keep their order.

## Declare a remote

```c
elk_client_options_t o = elk_client_options_defaults();
o.address    = "192.168.1.20";   /* an IP address: a name would be resolved while the servers wait */
o.port       = 502;
o.timeout_ms = 500;

if (elk_context_add_remote(ctx, "plc", &o, 1) != ELK_OK)    /* unit id 1 */
	fprintf(stderr, "remote: %s\n", elk_last_error(ctx));
```

The options are those of a [client](library-client.md), TLS and serial lines included. Nothing is connected yet: the remote connects on its first request and reconnects by itself after a failure. A context holds up to @ref ELK_MAX_REMOTES remotes and they live until @ref elk_destroy "elk_destroy()".

Declare the remote before you load a config that uses it: the actions of the file are checked against the remotes the context already has (and against those the file declares itself). A file may not declare a name the context has.

## An MQTT broker is a remote too

`ELK_TRANSPORT_MQTT` makes the remote a publisher instead of a Modbus client (the config's
[`(remote (transport mqtt))`](../config/remote/mqtt.md)): the context connects to the broker and pushes the
points that have a device prefix (@ref elk_device_set_mqtt_prefix "elk_device_set_mqtt_prefix()") and
an `id.mqtt` whenever their value changes. It takes no Modbus client options (no unit, timeout,
TLS or serial line), so set only `address` and `port`:

```c
elk_client_options_t o = elk_client_options_defaults();
o.transport = ELK_TRANSPORT_MQTT;
o.address = "127.0.0.1";
o.port    = 1883;

if (elk_context_add_remote(ctx, "broker", &o, 0) != ELK_OK)
	fprintf(stderr, "remote: %s\n", elk_last_error(ctx));

elk_device_set_mqtt_prefix(dev, "/boiler");
/* A point with .id.mqtt = "/temperature" is published at
 * 127.0.0.1:1883/boiler/temperature when it changes (and once when the broker accepts
 * the connection). */
```

## It runs inside your step loop

Requests are queued (16 per remote), sent one at a time and completed while the context waits: @ref elk_step "elk_step()", @ref elk_run "elk_run()", @ref elk_endpoint_step "elk_endpoint_step()" and the descriptors of @ref elk_poll_fds "elk_poll_fds()" (the table includes the sockets of the requests in flight) all drive them. Nothing blocks a server, however slow or dead the PLC is. A program that waits on its own loop with `elk_poll_fds()` therefore wakes when a reply arrives, and one that never steps the context never talks to the PLC.

## Queue requests from your code

```c
/* The on_write callback of the coil: a client switches coil 0 on, the PLC gets holding 5 = 1,
 * and holding 7 of this device receives input 3 of the PLC when its reply arrives. */
static void
forward(void* user, elk_device_t* dev, const elk_access_t* access)
{
	elk_t*		ctx = user;
	elk_target_t	holding5 = { .id.modbus = { ELK_HOLDING, 5 }, .type = ELK_TYPE_U16 };
	elk_target_t	input3   = { .id.modbus = { ELK_INPUT, 3 },   .type = ELK_TYPE_U16 };
	elk_value_t	one      = { .kind = ELK_VALUE_UINT, .value.as_u64 = 1 };

	if (!access->values[0])		/* the coil was switched off */
		return;
	if (elk_remote_write(ctx, "plc", &holding5, &one) != ELK_OK ||
	    elk_remote_read(ctx, "plc", &input3, dev, ELK_HOLDING, 7) != ELK_OK)
		fprintf(stderr, "remote: %s\n", elk_last_error(ctx));
}
```

```c
elk_point_on_write(dev, ELK_COIL, 0, forward, ctx);
```

This is the `on-write` action of the [Remotes](../config/remote/index.md) example, written as a [point callback](library-hooks.md#per-point-callbacks). Both calls take the same target and value as @ref elk_client_read "elk_client_read()" and @ref elk_client_write "elk_client_write()" (see [the client](library-client.md)). @ref elk_remote_write "elk_remote_write()" queues a write of one point: a coil (FC 05), a 16-bit holding register (FC 06) or a 32- or 64-bit type over 2 or 4 registers (FC 16), laid out by the type and the orders; the value must fit the type exactly, and whole numbers above 2^53 are refused for the 64-bit types because a remote carries numbers as doubles. @ref elk_remote_read "elk_remote_read()" queues a read of one point, decodes the registers with the type of the target and stores the reply in a point of a device of the context (a bit into a coil or discrete input, a register into a register) like a host write: the point freezes as after a client write and no hook or point callback runs. Strings cannot be sent or read through a remote. `target.unit` 0 means the remote's own unit id. Neither call waits for the PLC, so both are safe in a hook or callback; they fail with `ELK_ERR_INVALID` for an unknown remote, a bad argument or a full queue (the request is then dropped and counted).

## Read its state

```c
elk_remote_info_t info;

if (elk_remote_info(ctx, "plc", &info) == ELK_OK)
	printf("%s %s: %s, sent %llu, failed %llu, dropped %llu\n", info.name, info.endpoint,
	       info.ok ? "up" : "down", (unsigned long long)info.sent,
	       (unsigned long long)info.failed, (unsigned long long)info.dropped);
```

@ref elk_remote_count "elk_remote_count()" and @ref elk_remote_info_at "elk_remote_info_at()" walk them in declaration order. The same numbers are on `/metrics` and `GET /api/remotes` when the HTTP endpoint is on.

## See also

- [Remotes](../config/remote/index.md)
- [Talking to a Modbus server from C](library-client.md)
- [Python](../python/python-remotes.md)
