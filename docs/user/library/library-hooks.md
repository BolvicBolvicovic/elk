# Hooks in C

Install an access hook that vets client writes, react after accepted writes, log events in file records, and serve a FIFO that is refreshed just before a client reads it.

An access hook (@ref elk_access_fn "elk_access_fn") runs on the Modbus client path of one device. It is the embedded counterpart of subclassing a datastore: refresh a value right before a read, react to a write, or veto it. Install it with @ref elk_device_set_access_hook "elk_device_set_access_hook()" (NULL removes it; a device has one hook and a new one replaces it):

In the tutorial program, `main()` installs its function `on_access` on the station's device, passing the address of its `struct station` (see [step 1](../tutorial/tutorial-device.md)) as the `user` pointer, which the library hands back to the hook on every call:

```c
elk_device_set_access_hook(st.dev, on_access, &st);
```

The hook gets the `user` pointer, the device and a @ref elk_access_t "elk_access_t" describing the request: `kind` (read or write), the `target`, the `function_code` and the fields the target uses. For the four tables those are `space`, the first `address`, the `count` of registers or bits and, for writes, the raw `values` about to be stored (bits as 0 or 1; NULL for reads). Return 0 to let the request go on, or a Modbus exception code to answer instead. A vetoed write changes nothing, so [writes stay all-or-nothing](../modbus/writes.md).

## Where the hook runs

- Reads (FC 01, 02, 03, 04, the read half of FC 17 and the `registers` action of [user-defined function codes](../modbus/user-defined-function-codes.md)): after the range is known to be defined and before the table is read, so the client receives what the hook stored.
- Writes (FC 05, 06, 0F, 10, 16 and the write half of FC 17): after the range is known to be defined and writable, before anything is stored. FC 16 reports the masked result that would be stored. FC 17 runs the write hook first, then (once the write is applied) the read hook; an exception from the read hook leaves the write applied.
- An undefined address, a read-only point or a machine-driven point answers exception 02 without calling the hook. That is why the example's read-only site name needs no rule in the hook.
- The exception counts like any other the simulator answers (diagnostic counter, metrics). With `broadcast-execute` on, the hook runs once per device, and faults still act on the response.
- Diagnostics (FC 08) and device identification (FC 2B/0E) are not covered.

The hook runs on the thread that steps the endpoint, so it may call the other `elk_device_*` functions on the same device (the example calls `get_value`, `set_fifo` and the file-record writes), but it must not block: no other client is served meanwhile. The pointers in the access are valid only during the call. A hook is not part of a config and does not survive @ref elk_destroy "elk_destroy()".

## Reacting after a write

The access hook runs before a write, so it cannot tell that the write happened. A *post-write hook* (@ref elk_written_fn "elk_written_fn", installed with @ref elk_device_set_written_hook "elk_device_set_written_hook()") runs after a Modbus client write was applied: the embedded counterpart of pymodbus `setValues`. The example uses it to count and log accepted writes and to put setpoint and mode changes in the event log, instead of polling the registers every tick:

```c
if (a->address <= HOLD_MODE && end > HOLD_MODE)
	log_event(st, EVT_MODE | a->values[HOLD_MODE - a->address]);
```

In the tutorial program `main()` installs `on_written` the same way as the access hook (`elk_device_set_written_hook(st.dev, on_written, &st)`). In the excerpt, `a` is the access describing the write that was applied, `st` the station struct and `end` the first address after the written range; the program writes a line to the event log (below) when the range covers the mode register. It gets the same @ref elk_access_t "elk_access_t" as the access hook, with `kind` always `ELK_ACCESS_WRITE` and `values` the registers that were stored (bits as 0 or 1; for FC 16 the masked result). It runs once per written range: FC 05, 06, 0F, 10, 16, the write half of FC 17 (before the read half is answered) and, once per sub-request in order, FC 15 file records (`ELK_TARGET_FILE_RECORD`). With `broadcast-execute` on it runs once per device.

- It does not run for a write the access hook vetoed, for a request answered with an exception, or for host calls (`elk_device_write`, `set_value`, the HTTP control API, machines). That is why `log_event` and the other `elk_device_*` calls it makes do not trigger it again.
- Built-in faults only alter the response, so the hook runs even when the response is then dropped, delayed or corrupted, and a `restart` fault resets the device after the response is built, so the hook has already run.
- There is one per device, a new one replaces it and NULL removes it. It runs on the endpoint thread, must not block and the `values` pointer is valid only during the call.

In the self-test, a refused setpoint leaves the event counter alone and an accepted one advances it by one:

```text
  ok   the refused write did not reach the post-write hook
  ok   the post-write hook logged the setpoint event
```

## A vendor function code

Some devices answer function codes the standard does not define. The pump station answers the vendor code 0x41, "read station status block", with a block computed from the live values at request time. @ref elk_device_add_function_code "elk_device_add_function_code()" defines it with a callback (@ref elk_function_fn "elk_function_fn"), the programmable counterpart of the config's `(function-code ...)`:

```c
elk_device_add_function_code(st.dev, FC_STATUS_BLOCK, status_block, &st);
```

`FC_STATUS_BLOCK` is the program's constant for 0x41, `status_block` its callback and `&st` the `user` pointer again. `status_block` gets the request data (one byte, the block id) and writes the reply data: block id, mode, flags (high, low, running), level in cm, outflow in 0.1 m3/h and the hook's refusal count, read with `elk_device_get_value()` and `elk_device_read()`. It returns 0 to reply, a Modbus exception code to refuse (an unknown block id answers 3) or `ELK_FUNCTION_NO_RESPONSE` for silence. The request counts in the diagnostic counters and metrics like any other, and faults and listen-only apply. See [user-defined function codes](../modbus/user-defined-function-codes.md#programmable-from-c-and-python) for the rules (1-127, not built in, 8 per device).

```text
  ok   FC 0x41 returns the status block computed from the live values
  ok   FC 0x41 with an unknown block id: exception 03
```

## Targets

`target` is `ELK_TARGET_TABLE` (0) unless the request reaches another store, and the fields a target does not use are zero. Code that handles only tables must check it, because the other targets also reach hooks written before they existed; the example's hook starts with that dispatch.

| `target` | Function codes | Fields used |
|---|---|---|
| `ELK_TARGET_TABLE` | 01-06, 0F, 10, 16, 17, user-defined `registers` | `space`, `address`, `count`, `values` (writes) |
| `ELK_TARGET_FILE_RECORD` | 14, 15 | `file`, `address` (first record), `count` (records), `values` (writes) |
| `ELK_TARGET_FIFO` | 18 | `address` (the queue's pointer address), reads only |
| `ELK_TARGET_CANOPEN` | 2B/0D | `node`, `index`, `subindex`, `address` (byte offset), `count` (bytes), `data`/`data_len` (writes) |

- FC 14 (Read File Record): after the whole request is validated, the read hook runs once per sub-request in request order, then the response is built, so records the hook rewrote are what the client reads. A nonzero return answers that exception and later sub-requests are not offered to the hook.
- FC 15 (Write File Record): after validation, the write hook runs for every sub-request in order before anything is written; a nonzero return writes nothing.
- FC 18 (Read FIFO Queue): after the address is known to exist and before the queue is read.
- FC 2B/0D (CANopen): once the object exists and the range is inside it. A veto is answered as the extended failure `CE` with the SDO abort code `0x08000020`, whatever nonzero value is returned, because the CANopen response has no place for a Modbus exception code (see [CANopen General Reference](../modbus/fc2b-0d-canopen-general-reference.md)).

## CANopen objects

For FC 2B/0D, @ref elk_device_add_canopen_object "elk_device_add_canopen_object()" adds an object (node 1-127, index, subindex, 1-238 bytes), and @ref elk_device_read_canopen "elk_device_read_canopen()" and @ref elk_device_write_canopen "elk_device_write_canopen()" move bytes at an offset from the host. The pump station has none; the hook receives `ELK_TARGET_CANOPEN` accesses with `node`, `index` and `subindex` when a client reads or writes one.

## Watching and rewriting frames

The hooks above work on requests the device understood. A *frame hook* (@ref elk_frame_fn "elk_frame_fn", installed per endpoint with @ref elk_endpoint_set_frame_hook "elk_endpoint_set_frame_hook()") sees the transport frames themselves, so a host can log traffic, or rewrite and drop frames to test a client against corrupt or missing answers; fixed fault injection covers only fixed cases. It is the counterpart of pymodbus `trace_packet`. It works on every transport: TCP (also with TLS, as plaintext), UDP, RTU (PTY, device, fd), RTU over TCP and UDP, ASCII (PTY, device, fd), ASCII over TCP and UDP.

This example is not part of the tutorial program. The hook below prints every frame and breaks the CRC of every RTU-over-TCP answer (it uses the `elk_frame_t` described after it):

```c
static size_t
trace(void* user, elk_endpoint_t* endpoint, elk_frame_t* f)
{
	(void)user;
	(void)endpoint;
	printf("%s %s %zu bytes\n", f->direction == ELK_FRAME_RECEIVED ? "rx" : "tx", f->peer, f->len);
	if (f->direction == ELK_FRAME_SENT && f->mode == ELK_MODE_RTU_TCP)
		f->data[f->len - 1] ^= 0xFF;	/* break the CRC of every answer */
	return f->len;
}

elk_endpoint_set_frame_hook(endpoint, trace, NULL);
```

What the hook sees, as `elk_frame_t` (`direction`, `mode`, `peer`, `data`, `len`, `capacity`):

- **Received**: once per complete frame as the transport delimits it, before any validation or decoding. That is the MBAP ADU (7-byte header plus PDU) for TCP and UDP (for UDP every datagram that is not empty or oversized, well formed or not), the RTU frame with unit id and CRC for the RTU modes, and the ASCII frame from the colon through CR LF for the ASCII modes. On RTU byte streams and RTU over TCP the CRC is what delimits a frame, so only frames with a valid CRC reach the hook (the hook can still break it); an RTU-over-UDP datagram is passed whole. Bytes the framer throws away before a frame exists (resynchronization garbage, partial-frame timeouts, CR, LF and spaces between ASCII frames) are not shown.
- **Sent**: once per complete encoded response, after fault injection (a `corrupt` fault is already applied) and just before it is written or queued. With a `delay` fault the hook runs when the response is built, not when the delayed bytes leave. Nothing is shown when there is no response (broadcast, `drop` fault, listen-only, bad CRC, unknown unit). A [endpoint fault](library-endpoint-faults.md) acts after the hook: the hook sees the frame as the endpoint built it, before the link delays, drops or corrupts it.
- `peer` is the client text of the request log line (`ip:port`); it is `""` on a serial byte stream. `data` holds `len` bytes and has room for `capacity`: 260 for MBAP, 256 for RTU and 513 for ASCII, so a rewrite may lengthen a frame up to that.

The return value is the new length of the frame:

- The length it was given (or another length up to `capacity`) lets the frame go on. A received frame is then validated and decoded exactly as if the rewritten bytes had arrived: the hook can corrupt a CRC or LRC, change a register address, change the unit id. On TCP a rewritten MBAP header that no longer fits the frame is ignored and counted as rejected; the connection stays open.
- 0 drops the frame. A dropped received frame is treated as never received: no processing, no counters, no response. A dropped response is not sent; the TCP connection stays open and the metrics already recorded for the request are unchanged.
- A value above `capacity` drops the frame like 0 and logs a warning.

The hook runs on the thread that calls @ref elk_endpoint_step "elk_endpoint_step()" or @ref elk_endpoint_run "elk_endpoint_run()", must not block, and must not close or step the endpoint; it may call `elk_device_*`. The frame and `peer` are valid only during the call. An endpoint has one hook, a new one replaces it and NULL removes it. It is not part of a config, and HTTP endpoint traffic is not shown.

To read what the hook sees, @ref elk_decode_frame "elk_decode_frame()" turns the bytes of a frame into text or JSON (every field of the ADU and the PDU, with the checksum verdict), without a context or an endpoint; it is the library side of `elk --decode` ([Decoding frames](../modbus/decoding-frames.md)). It only reads its input, so the hook may call it on `f->data`:

```c
char text[ELK_DECODE_BUFFER_SIZE];
size_t len;

elk_decode_frame(f->data, f->len, ELK_FRAMING_AUTO, ELK_DIRECTION_AUTO, false, text, sizeof(text), &len);
puts(text);
```

It returns `ELK_OK`, or `ELK_ERR_FRAME` for a damaged frame (the text is complete and lists the problems), `ELK_ERR_NOMEM` when the buffer is too small (`ELK_DECODE_BUFFER_SIZE` always suffices) and `ELK_ERR_INVALID` for NULL arguments or a frame above 4096 bytes.

## Watching connections

A *connection hook* (@ref elk_connection_fn "elk_connection_fn", installed per endpoint with @ref elk_endpoint_set_connection_hook "elk_endpoint_set_connection_hook()") tells the host when a client connects to or leaves an endpoint. It is the counterpart of pymodbus `trace_connect`:

```c
static void
on_connection(void* user, elk_endpoint_t* endpoint, const elk_connection_t* c)
{
	(void)user;
	(void)endpoint;
	if (c->connected)
		printf("#%llu %s connected\n", (unsigned long long)c->id, c->peer);
	else
		printf("#%llu %s left (reason %d)\n", (unsigned long long)c->id, c->peer, c->reason);
}

elk_endpoint_set_connection_hook(endpoint, on_connection, NULL);
```

`elk_connection_t` holds `connected`, `id`, `mode`, `peer` and `reason`:

- It works for the connection-oriented transports `ELK_MODE_TCP` (also with TLS), `ELK_MODE_RTU_TCP` and `ELK_MODE_ASCII_TCP`. UDP, serial, PTY and fd endpoints have no connections: setting the hook there succeeds (so a host can treat every endpoint the same) and it never fires.
- **Open**: sent when the endpoint accepts the socket, before any data and before a TLS handshake. A client refused because all 32 slots are in use is never accepted and is not reported.
- **Close**: sent exactly once for every connection that was announced, with `reason`: `ELK_CLOSE_PEER` (end of stream or hang-up), `ELK_CLOSE_IDLE_TIMEOUT`, `ELK_CLOSE_DISCONNECT_FAULT`, `ELK_CLOSE_RESTART_FAULT` (an [endpoint restart](../config/endpoint/fault-restart.md) took the endpoint down), `ELK_CLOSE_TLS` (TLS setup failure, failed handshake or handshake timeout; the open event came first), `ELK_CLOSE_ENDPOINT_STOP` (the endpoint or context was closed with the client connected, including at the end of @ref elk_run "elk_run()") or `ELK_CLOSE_ERROR` (socket error, bad MBAP header, full receive buffer). Connections already open when the hook is installed are not announced and produce no close event.
- `id` is the same in the open and the close event and is never reused by the endpoint, so a reused connection slot gets a new id. `peer` is `ip:port`, as in the log lines and in `elk_frame_t.peer`, and is valid only during the call.

The hook runs with the context lock held on the thread that steps or closes the endpoint, must not block, and must not close or step the endpoint; it may call `elk_*` functions. An endpoint has one hook, a new one replaces it and NULL removes it. It is not part of a config.

