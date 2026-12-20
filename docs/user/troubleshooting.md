# When something does not work

Most problems with a simulation come from a handful of causes, and elk tells you which one if you know
where to look. This page walks through the ones you are most likely to meet, with the message you will
see and the change that fixes it. Start with the last command: `./elk --check=verbose my-device.scm`
reads the file, reports its first problem with the line number and exits without opening a port.

## elk does not start

**`cannot listen on 127.0.0.1:1502: Address already in use`.** Another program, or another copy of
elk, owns the port. elk exits with status 2. Stop the other one, or choose another `(port N)` in the
`(endpoint ...)` form.

```text
[warn] [tcp] cannot listen on 127.0.0.1:1502: Address already in use
```

**`endpoint 'udp' serves no device; add (endpoints "udp") to a device`.** An endpoint serves only the
devices that list it. When a config has several endpoints, give each device an `(endpoints "NAME" ...)`
form. A config with one endpoint and one device needs none.

**`devices 'd' and 'e' both use unit-id 1`.** Two devices on one endpoint need different unit ids. With
several endpoints the same unit id may be used on different ones; see [unit ids](modbus/unit-ids.md).

**`the endpoint has no name; set options.name`** (C and Python). An endpoint that a program creates needs
an `id`, and the devices it should serve list that id. Start an endpoint of the file with
`elk_add_endpoint()` on what `elk_load_config()` returned, or build a context from it with `elk_build()` (Python
`Context.build()` of what `elk.load_config()` returned, or `Context.serve()` of its `endpoints`), or set `options.name` and bind the
devices; [Serving from C and Python](library/library-serve.md) shows both.

## A client gets an exception

**Exception 02, illegal data address, on every read.** The address has no point, or the point is
`write-only` or `private` (`(access write-only)` in a config, `.access = ELK_POINT_WRITE_ONLY` in C, `access="write-only"` in Python):

```scheme
(point "level" (id (modbus (holding 0))) (static 5) (access write-only))
```

Remove the option, or use `read-write` or `read-only`, to let clients read it.

**Exception 02 on a write.** The point's `access` is `read-only` or `private`, it is a discrete or input point, a machine
owns it, or the write touches an address that no point owns. A write is refused as a whole, and nothing
of the request is stored.

**Exception 03, illegal data value.** The point has a `range` and the value is outside it.

**Exception 0B, or no answer at all.** No device has the unit id the client asked for. The MBAP
transports (`tcp`, `udp`) answer exception 0B; RTU and ASCII stay silent, as a real bus does. Check the
unit id of the client against `(id (modbus N))`, or declare an [any-unit](config/device/any-unit.md)
device.

The full list is on the [Modbus exceptions](modbus/exceptions.md) page, and
[`elk -v`](observability/logs.md) logs every request with its answer, which is the quickest way to see
what your client really sent.

## The values are not what you expect

**A ramp stopped moving.** A client write to a writable point turns it into a static value, which is
how a test changes a sensor. Restart elk or use the `restart` fault, or see [client writes](config/behaviours/client-writes.md).

**A point driven by a machine ignores a write.** A machine owns the points it sets, and clients cannot
write them. Change the input of the machine instead, or move the logic into your own program.

**Two runs differ.** Noise and `percent` faults draw from the random generator of the endpoint, so set a
`(seed N)` to repeat them; timing is real time. [How elk runs](explanation/how-elk-runs.md) explains
what repeats and what does not.

## Nothing arrives on MQTT

See [If nothing arrives](mqtt-publish.md#if-nothing-arrives): a refused login, a point without a
topic, or a broker that is not on this machine.

## Still stuck

Run `./elk -v --log-format json my-device.scm` and read what elk logs for each request, then compare it
with the [error index](config/errors.md), which lists every message `--check` can print and what to
change. If you think it is a bug, open an issue with the config and the log.
