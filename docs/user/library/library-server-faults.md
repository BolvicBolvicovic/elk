# Server faults

Delay, drop, corrupt or cut the replies of a whole server, whatever device answers and whatever protocol it speaks.

A *device fault* ([`fault`](../config/faults/fault.md), @ref elk_set_fault "elk_set_fault()" on a device) belongs to one device: it changes the response that device builds for a request. A *server fault* belongs to the server, the endpoint that carries the frames. It does not look at the request or the device, only at each reply frame about to leave, and damages the bytes on the wire. Use it to test how a client copes with a flaky connection or line, with the same server and devices.

There are four kinds, all set with the same call as a device fault, @ref elk_set_fault "elk_set_fault()", given a server:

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
if (elk_server_set_fault(server, ELK_FAULT_DELAY, &lag) != ELK_OK)
	fprintf(stderr, "error: %s\n", elk_last_error(ctx));

elk_fault_t lose = elk_fault_defaults(ELK_FAULT_DROP);

lose.percent = 0;                   /* a schedule replaces the percent */
lose.schedule_count = 1;
lose.schedule[0].count = 2;         /* the first two replies are lost, then all is well */
elk_server_set_fault(server, ELK_FAULT_DROP, &lose);

elk_server_clear_fault(server, ELK_FAULT_DELAY);
```

The options are those of @ref elk_fault_t "elk_fault_t": a `percent` per reply, or a schedule (`after_ms` and `count` per step, the first step counted from the moment the fault was set). `mode` must stay `ELK_CORRUPT_PDU`, because a server fault corrupts bytes, not registers or checksums. @ref elk_server_set_fault "elk_server_set_fault()" replaces the server fault of that kind and takes effect with the next reply; @ref elk_server_clear_fault "elk_server_clear_fault()" removes it (`ELK_ERR_INVALID` when that kind is not set). Server faults belong to the running server and are forgotten when the server is closed. A config describes them with `(fault ...)` inside `(server ...)`, the same form as a device fault, see [`(server (fault ...))`](../config/server/fault.md): the server created from the config starts with them set, through the same checks as this call.

## What the fault acts on

- It acts once per reply frame, after the device faults, after the response was encoded and after the [frame hook](library-hooks.md) saw it. The hook therefore sees the frame as the server built it, and `elk_frames_total{direction="sent"}` counts it, even when the server then drops it. `elk_bytes_total{direction="sent"}` counts only the bytes really written.
- `corrupt` damages the frame as it goes on the wire (MBAP header, unit, PDU, or the CRC or LRC of an RTU or ASCII frame), so the client usually sees a bad frame or a wrong value; which byte is chosen by the dice. A request that gets no reply at all (a broadcast, a device `drop`) has no frame to damage.
- Delays add up: a device `delay` of 200 ms and a server `delay` of 200 ms hold the reply for 400 ms in all. On a serial line with RS-485 control the turnaround starts when the held reply is released.
- `disconnect` closes the connection instead of writing the reply, like the device fault of the same name; the [connection hook](library-hooks.md) reports `ELK_CLOSE_DISCONNECT_FAULT`.
- Every kind counts in `elk_endpoint_faults_total{kind="..."}` ([metrics](../observability/metrics/elk-endpoint-faults-total.md)): one per reply the fault acted on. When several kinds fire for the same reply, `disconnect` wins over `drop`, and `drop` over `delay` and `corrupt`, and only the winner counts.

## Determinism

A percent roll or a corrupt byte uses a random generator seeded from the server's `seed` option, so the same seed and the same traffic give the same faults. The server faults have a generator of their own: adding or removing a server fault never changes which requests a device fault hits.

## Python

```python
server.set_fault("delay", delay_ms=800, percent=30)
server.set_fault("drop", schedule=[(0, 2)])   # the first two replies are lost
server.clear_fault("delay")
```

`Server.set_fault()` takes the same arguments as `Device.set_fault()` (`code` must stay 0) and raises `ElkError` for what the C call refuses.

Python reads the ones a loaded config describes with `Context.config_server_faults()` (C: `elk_config_server_fault()`).

The [HTTP control API](../observability/api/api-set-fault.md) sets, lists and clears the same faults on `/api/endpoint/faults`, with the body and answers of a device fault.
