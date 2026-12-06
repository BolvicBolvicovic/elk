# Link faults in C

Delay, drop, corrupt or cut the replies of a whole server, whatever device answers and whatever protocol it speaks.

A *device fault* ([`fault`](../config/faults/fault.md), @ref elk_device_set_fault "elk_device_set_fault()") belongs to one device: it changes the response that device builds for a request. A *link fault* belongs to the server, the endpoint that carries the frames. It does not look at the request or the device, only at each reply frame about to leave, and damages the bytes on the wire. Use it to test how a client copes with a flaky connection or line, with the same server and devices.

There are four kinds, all set with @ref elk_server_set_link_fault "elk_server_set_link_fault()":

| Kind | What happens to a reply | Modes |
|------|-------------------------|-------|
| `ELK_FAULT_DELAY` | it is held `delay_ms` longer (1 to 60000) | all |
| `ELK_FAULT_DROP` | it is never written; the connection stays open | all |
| `ELK_FAULT_DISCONNECT` | it is never written and the connection is closed (reason `ELK_CLOSE_DISCONNECT_FAULT`) | `tcp`, `rtu-tcp`, `ascii-tcp` |
| `ELK_FAULT_CORRUPT` | one byte of the frame is flipped (XOR `0xFF`) | all |

Any other kind (`exception`, `restart`, `sensor-disconnect`) is a device fault and is refused with `ELK_ERR_INVALID`, as is `disconnect` on a mode without connections (UDP, serial lines).

```c
elk_fault_t lag = elk_fault_defaults(ELK_FAULT_DELAY);

lag.delay_ms = 800;
lag.percent  = 30;                  /* three replies in ten */
if (elk_server_set_link_fault(server, ELK_FAULT_DELAY, &lag) != ELK_OK)
	fprintf(stderr, "error: %s\n", elk_last_error(ctx));

elk_fault_t lose = elk_fault_defaults(ELK_FAULT_DROP);

lose.percent = 0;                   /* a schedule replaces the percent */
lose.schedule_count = 1;
lose.schedule[0].count = 2;         /* the first two replies are lost, then all is well */
elk_server_set_link_fault(server, ELK_FAULT_DROP, &lose);

elk_server_clear_link_fault(server, ELK_FAULT_DELAY);
```

The options are those of @ref elk_fault_t "elk_fault_t": a `percent` per reply, or a schedule (`after_ms` and `count` per step, the first step counted from the moment the fault was set). `mode` must stay `ELK_CORRUPT_PDU`, because a link fault corrupts bytes, not registers or checksums. @ref elk_server_set_link_fault "elk_server_set_link_fault()" replaces the link fault of that kind and takes effect with the next reply; @ref elk_server_clear_link_fault "elk_server_clear_link_fault()" removes it (`ELK_ERR_INVALID` when that kind is not set). Link faults belong to the running server: they are not part of a config and are forgotten when the server is closed.

## What the fault acts on

- It acts once per reply frame, after the device faults, after the response was encoded and after the [frame hook](library-hooks.md) saw it. The hook therefore sees the frame as the server built it, and `elk_frames_total{direction="sent"}` counts it, even when the link then drops it. `elk_bytes_total{direction="sent"}` counts only the bytes really written.
- `corrupt` damages the frame as it goes on the wire (MBAP header, unit, PDU, or the CRC or LRC of an RTU or ASCII frame), so the client usually sees a bad frame or a wrong value; which byte is chosen by the dice. A request that gets no reply at all (a broadcast, a device `drop`) has no frame to damage.
- Delays add up: a device `delay` of 200 ms and a link `delay` of 200 ms hold the reply for 400 ms in all. On a serial line with RS-485 control the turnaround starts when the held reply is released.
- `disconnect` closes the connection instead of writing the reply, like the device fault of the same name; the [connection hook](library-hooks.md) reports `ELK_CLOSE_DISCONNECT_FAULT`.
- Every kind counts in `elk_link_faults_total{kind="..."}` ([metrics](../observability/metrics/elk-link-faults-total.md)): one per reply the fault acted on. When several kinds fire for the same reply, `disconnect` wins over `drop`, and `drop` over `delay` and `corrupt`, and only the winner counts.

## Determinism

A percent roll or a corrupt byte uses a random generator seeded from the server's `seed` option, so the same seed and the same traffic give the same faults. The link has a generator of its own: adding or removing a link fault never changes which requests a device fault hits.

## Python

```python
server.set_link_fault("delay", delay_ms=800, percent=30)
server.set_link_fault("drop", schedule=[(0, 2)])   # the first two replies are lost
server.clear_link_fault("delay")
```

`Server.set_link_fault()` takes the kind (a `FaultKind` or its name), `percent`, `delay_ms`, `mode` and `schedule` like `Device.set_fault()` and raises `ElkError` for what the C call refuses.

> **Note:** The config file has no key for link faults yet, and neither has the HTTP control API; they are set from code.
