# Endpoint faults

In this chapter we delay, drop, corrupt or cut the replies of a whole endpoint, or restart the endpoint, whatever device answers and whatever protocol it speaks. At the end you can test how a client copes with a flaky connection without touching a device.

A *device fault* ([`fault`](../config/faults/fault.md), @ref elk_set_fault "elk_set_fault()" on a device) belongs to one device. It changes the response that device builds for a request.

An *endpoint fault* belongs to the endpoint, the part that carries the frames. It does not look at the request or the device, only at each reply frame about to leave, and it damages the bytes on the wire. We use it to test how a client copes with a flaky connection or line, with the same endpoint and devices.

There are five kinds, all set with @ref elk_set_fault "elk_set_fault()":

| Kind | What happens to a reply | Modes |
|------|-------------------------|-------|
| `ELK_FAULT_DELAY` | it is held `delay_ms` longer (1 to 60000) | all |
| `ELK_FAULT_DROP` | it is never written; the connection stays open | all |
| `ELK_FAULT_DISCONNECT` | it is never written and the connection is closed (reason `ELK_CLOSE_DISCONNECT_FAULT`) | `tcp`, `rtu-tcp`, `ascii-tcp` |
| `ELK_FAULT_CORRUPT_PDU` | one byte of the frame is flipped (XOR `0xFF`) | all |
| `ELK_FAULT_RESTART` | it is never written and the endpoint restarts: every connection (reason `ELK_CLOSE_RESTART_FAULT`) and the listener, socket or line go down for `down_ms` (0 to 60000), then it serves again at the same address; the devices keep their state | all |

Any other kind (`error`, `corrupt-register`, `corrupt-checksum`, `sensor-disconnect`) is a device fault, and is refused with `ELK_ERR_INVALID`. So is `disconnect` on a mode without connections (UDP, serial lines).

Here is how we set and clear them:

```c
elk_fault_t lag = { .kind = ELK_FAULT_DELAY };

lag.delay_ms = 800;
lag.percent  = 30;                  /* three replies in ten */
if (elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_ENDPOINT, endpoint }, &lag) != ELK_OK)
	fprintf(stderr, "error: %s\n", elk_last_error(ctx));

elk_fault_t lose = { .kind = ELK_FAULT_DROP };

lose.percent = 0;                   /* a schedule replaces the percent */
lose.schedule_count = 1;
lose.schedule[0].count = 2;         /* the first two replies are lost, then all is well */
elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_ENDPOINT, endpoint }, &lose);

elk_clear_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_ENDPOINT, endpoint }, ELK_FAULT_DELAY);
```

`ELK_FAULT_RESTART` on an endpoint is not the `ELK_FAULT_RESTART` of a device. The device one is a power cycle of that device: it resets its points and machines and keeps the connection. The endpoint one has a `down_ms` that is the down time, and it leaves the devices as they are. A device refuses a non-zero `down_ms` with `ELK_ERR_INVALID`.

## Options and calls

The options are those of @ref elk_fault_t "elk_fault_t": its `kind`, then a `percent` per reply, or a schedule (`after_ms` and `count` per step, the first step counted from the moment the fault was set). The corrupt kind must be `ELK_FAULT_CORRUPT_PDU`, because an endpoint fault corrupts bytes, not registers or checksums.

Three calls manage the faults. Each takes an @ref elk_fault_owner_t "elk_fault_owner_t" that names the endpoint (`ELK_OBJECT_ENDPOINT`, by id); the same calls take a device (`ELK_OBJECT_DEVICE`, by name) for a device fault:

- @ref elk_set_fault "elk_set_fault()" replaces the endpoint fault of the kind of the fault it is given, and takes effect with the next reply.
- @ref elk_clear_fault "elk_clear_fault()" removes it. It returns `ELK_ERR_INVALID` when that kind is not set.
- @ref elk_get_fault "elk_get_fault()" reads it back as an @ref elk_fault_t "elk_fault_t". It returns `ELK_ERR_INVALID` when that fault is not set.

Endpoint faults belong to the running endpoint, and are forgotten when the endpoint is closed.

A config describes them with `(fault ...)` inside `(endpoint ...)`, the same form as a device fault: see [`(endpoint (fault ...))`](../config/endpoint/fault.md). The endpoint created from the config starts with them set, through the same checks as this call.

## What the fault acts on

- It acts once per reply frame: after the device faults, after the response was encoded and after the [frame hook](library-hooks.md) saw it. The hook therefore sees the frame as the endpoint built it, and `elk_frames_total{direction="sent"}` counts it, even when the endpoint then drops it. `elk_bytes_total{direction="sent"}` counts only the bytes really written.
- `corrupt` damages the frame as it goes on the wire: the MBAP header, the unit, the PDU, or the CRC or LRC of an RTU or ASCII frame. The client usually sees a bad frame or a wrong value. The dice choose the byte. A request that gets no reply at all (a broadcast, a device `drop`) has no frame to damage.
- Delays add up. A device `delay` of 200 ms and an endpoint `delay` of 200 ms hold the reply for 400 ms in all. On a serial line with RS-485 control, the turnaround starts when the held reply is released.
- `disconnect` closes the connection instead of writing the reply, like the device fault of the same name. The [connection hook](library-hooks.md) reports `ELK_CLOSE_DISCONNECT_FAULT`.
- `restart` closes every connection and the listener (TCP, TLS), the socket (UDP), or silences the line (serial) for `delay_ms`. Then it opens it again at the same address and port. See [`(endpoint (fault (kind restart)))`](../config/endpoint/fault-restart.md) for each mode.
- A listener or socket that cannot be opened again, because the port was taken meanwhile, is retried every 500 ms, and the endpoint stays down. The HTTP `GET /api/endpoint/faults` shows `down` and `reopen_failures`.
- A serial line keeps its descriptor, because a PTY or a host fd cannot be reopened reliably, and discards what arrives while down.
- Every kind counts in `elk_endpoint_faults_total{kind="..."}` ([metrics](../observability/metrics/elk-endpoint-faults-total.md)): one per reply the fault acted on. When several kinds fire for the same reply, `restart` wins over `disconnect`, `disconnect` over `drop`, and `drop` over `delay` and `corrupt`. Only the winner counts.

## Determinism

A percent roll or a corrupt byte uses a random generator seeded from the endpoint's `seed` option, so the same seed and the same traffic give the same faults. The endpoint faults have a generator of their own. Adding or removing an endpoint fault therefore never changes which requests a device fault hits.

## Python

```python
endpoint.set_fault("delay", delay_ms=800, percent=30)
endpoint.set_fault("drop", schedule=[(0, 2)])   # the first two replies are lost
endpoint.set_fault("restart", down_ms=2000, percent=5)   # 1 reply in 20 takes the endpoint down for 2 s
endpoint.clear_fault("delay")
endpoint.fault("delay")    # {'percent': 30, 'delay_ms': 800}, or None when it is not set
```

`Endpoint.set_fault()` takes the same arguments as `Device.set_fault()` (`code` must stay 0) and raises `ElkError` for what the C call refuses. `Endpoint.fault()` returns the same keyword arguments, or None.

The endpoints a loaded config describes carry their faults: `faults` of each @ref elk_endpoint_options_t "elk_endpoint_options_t" that `elk_load_config()` returns, which `elk_add_endpoint()` sets (Python: `BuildEndpoint.faults` from `load_config()`, which `Context.build()` and `Context.serve()` set).

The [HTTP control API](../observability/api/api-set-fault.md) sets, lists and clears the same faults on `/api/endpoint/faults`, with the body and answers of a device fault.

## Where next

Endpoint faults damage the wire, and device faults change the answer. [Faults](../explanation/faults.md) explains how the two fit together, and [Step 5 of the tutorial](../tutorial/tutorial-faults.md) sets both from a test.
