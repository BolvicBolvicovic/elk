# Putting a real PLC behind your simulated device from C

Declare a remote and your devices become the slave side of a chain: your tests talk to the context, the context talks to a real PLC.

A *remote* is a PLC that a context is the master of: point actions and machines write to it with `remote-write`, read it with `remote-read`, and look at `remote-ok?` and `remote-age-ms` (see [Remotes](../config/remote/index.md) for the statements). A remote is declared in a config file with a `(remote ...)` form or in code with @ref mogbus_context_add_remote "mogbus_context_add_remote()"; both give the same thing.

## Declare a remote

```c
mogbus_client_options_t o = mogbus_client_options_defaults();
o.host       = "192.168.1.20";   /* an IP address: a name would be resolved while the servers wait */
o.port       = 502;
o.timeout_ms = 500;

if (mogbus_context_add_remote(ctx, "plc", &o, 1) != MOGBUS_OK)    /* unit id 1 */
	fprintf(stderr, "remote: %s\n", mogbus_last_error(ctx));
```

The options are those of a [client](library-client.md), TLS and serial lines included. Nothing is connected yet: the remote connects on its first request and reconnects by itself after a failure. A context holds up to @ref MOGBUS_MAX_REMOTES remotes and they live until @ref mogbus_destroy "mogbus_destroy()".

Declare the remote before you load a config that uses it: the actions of the file are checked against the remotes the context already has (and against those the file declares itself). A file may not declare a name the context has.

## It runs inside your step loop

Requests are queued (16 per remote), sent one at a time and completed while the context waits: @ref mogbus_step "mogbus_step()", @ref mogbus_run "mogbus_run()", @ref mogbus_server_step "mogbus_server_step()" and the descriptors of @ref mogbus_poll_fds "mogbus_poll_fds()" (the table includes the sockets of the requests in flight) all drive them. Nothing blocks a server, however slow or dead the PLC is. A program that waits on its own loop with `mogbus_poll_fds()` therefore wakes when a reply arrives, and one that never steps the context never talks to the PLC.

## Read its state

```c
mogbus_remote_info_t info;

if (mogbus_remote_info(ctx, "plc", &info) == MOGBUS_OK)
	printf("%s %s: %s, sent %llu, failed %llu, dropped %llu\n", info.name, info.endpoint,
	       info.ok ? "up" : "down", (unsigned long long)info.sent,
	       (unsigned long long)info.failed, (unsigned long long)info.dropped);
```

@ref mogbus_remote_count "mogbus_remote_count()" and @ref mogbus_remote_info_at "mogbus_remote_info_at()" walk them in declaration order. The same numbers are on `/metrics` and `GET /api/remotes` when the HTTP endpoint is on.

## See also

- [Remotes](../config/remote/index.md)
- [Talking to a Modbus server from C](library-client.md)
- [Python](../python/python-remotes.md)
