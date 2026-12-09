# Step 4: React to client writes and keep records

> **Summary:** Make the station correct what the real PLC would not accept, keep an event log and an alarm history that clients can read, and answer a vendor function code, with point callbacks in C and Python and with point actions in a config, and say plainly where a callback cannot do what an action can.

The real controller does not accept every write, and it keeps records a data logger reads. In C and
Python, the simulated station reacts with *point callbacks*, functions of your program that elk calls
when a Modbus client reads or writes one point (see
[the reference](../library/library-hooks.md#per-point-callbacks)):

- The *on-read callback* runs when a client reads the point, before the table value is served.
- The *on-write callback* runs after a client write that touches the point was applied, before the response is sent.

A callback cannot refuse a write: nothing can end a request before or after it ran. The station
therefore *corrects* instead: the on-write callback of the mode register puts the last good mode back
when the client wrote something that is not a mode, and the client reads the corrected value back.
Only a config can still fail a request on the write side — a failing `(on-write ...)` action answers
exception 04, after it ran — and `(access read-only)` refuses every write with exception 02.

Callbacks see only what a Modbus client does. Your own `set_value` and `write` calls (step 3) never
call them, so a callback can change the device without calling itself again.

A config has no callbacks, because it holds no code of yours. What it has instead is
[point actions](../config/actions/index.md): statements attached to a point with `on-read` and `on-write`
that run when a client reads or writes it, next to the callbacks a program may add. What each can do:

| | Callbacks (C, Python) | Actions (config) |
|---|---|---|
| React after a client write | yes, the point's `on_write` callback | yes, `on-write` |
| Put an unusable value back | yes, with a host write | yes, with `set!` |
| Fail the request with an exception | no: a callback cannot end a request | a failing action answers exception 04, after it ran |
| Write other points | yes, with host writes | yes, with `set!` |
| Write file records and FIFO queues | yes | no: statements reach points and variables only |
| Keep state between runs | variables of your program | `(var ...)` items |
| Refuse every write | yes, the point is `read_only` | `(access read-only)`, exception 02 |

`file` and `fifo` data (step 1) and `function-code` (below) are config forms too.

## Correct writes and record them

The station of this step has one rule and two records:

- A write of the mode (holding 2) with a value above 2 is corrected: the write is applied, then the on-write callback of the mode puts the last good mode back, so the client reads the last good one.
- After an accepted write of the mode, the event log (file 1) holds the number of mode changes in record 0 and the latest mode in record 1, and the alarm history (FIFO 0) holds the last modes, up to 31 of them.

The programs below serve the station of step 1 and then play a client that tries it. The C program
loads `station.scm` and adds the callback to the loaded device; the Python script builds the same
device in code, because a Python callback is attached where the point is declared. The config route
cannot write the file and the FIFO records (see the table above), so its station, `guard.scm`, keeps
the number of accepted mode changes and the latest mode in two more input registers, 30 and 31, in
place of the file and the FIFO — and it corrects the mode with an action, like the callbacks do.

```scheme
; guard.scm - the pump station of step 1, with the mode corrected by an action.

(endpoint "tcp" (mode tcp) (port 1502))

(device "pump-station"
  (unit-id 1)

  ; The mode: after every client write, a value that is not 0, 1 or 2 is put back to the last
  ; good mode, and every accepted write is counted in input 30 and recorded in input 31.
  (holding 2 (type u16) (static 1)
    (on-write
      (var last 1)
      (var bad #f)
      (set! bad (> self 2))
      (when bad
        (set! self last))
      (unless bad
        (set! last self)
        (set! (input 30) (+ (input 30) 1))
        (set! (input 31) self))))

  (holding 0 (type float32) (static 2.5))      ; level setpoint in metres
  (holding 10 (type string) (length 8) (access read-only) (static "NORTH-01"))  ; site name
  (coil 0)
  (discrete 0)
  (discrete 1)
  (discrete 2)
  (input 0 (type float32) (static 2.5))
  (input 2 (type float32) (static 40))
  (input 4 (type u16) (static 0))
  (input 10 (type u32) (static 0))

  ; The mode changes of the action: how many were accepted, and the latest mode.
  (input 30 (type u16) (static 0))
  (input 31 (type u16) (static 1)))
```

```c
/* guard.c - serve the pump station and correct what clients write to it. */
#include <stdio.h>
#include "elk.h"

/* The last modes a client wrote, kept by the program and handed to the callback as `user`. */
struct mode_history
{
	uint16_t modes[31]; /* oldest first; a FIFO holds at most 31 values */
	size_t count;       /* how many of them are used */
	uint16_t last_good; /* the last good mode, put back after a bad write */
};

/* The on_write callback of the mode register: runs after a client write that covers it was
 * applied. A mode that does not exist is put back to the last good one; an accepted one is
 * recorded. A callback cannot refuse the write, so the station corrects it instead. */
static void
mode_written(void* user, elk_device_t* dev, const elk_access_t* access)
{
	struct mode_history* history = user;

	/* Only a write that covers holding register 2, the mode, is recorded. `values` are the
	 * registers that were stored, starting at access->address. */
	if (access->address > 2 || access->address + access->count <= 2)
		return;

	uint16_t mode = access->values[2 - access->address];

	if (mode > 2)
	{
		elk_device_write(dev, ELK_HOLDING, 2, 1, &history->last_good);
		return;
	}
	history->last_good = mode;

	/* Event log, file 1: record 0 counts the changes, record 1 is the latest mode. */
	uint16_t event_log[2] = { 0, 0 };

	elk_device_read_file_records(dev, 1, 0, 2, event_log);
	event_log[0] += 1;
	event_log[1] = mode;
	elk_device_write_file_records(dev, 1, 0, 2, event_log);

	/* Alarm history, FIFO 0: the last 31 modes, oldest first. */
	if (history->count == 31)
	{
		memmove(history->modes, history->modes + 1, 30 * sizeof history->modes[0]);
		history->count = 30;
	}
	history->modes[history->count] = mode;
	history->count += 1;
	elk_device_set_fifo(dev, 0, (uint16_t)history->count, history->modes);
}

int
main(void)
{
	elk_t* ctx = NULL;
	elk_endpoint_t* server = NULL;
	struct mode_history history = { .count = 0, .last_good = 1 };

	if (elk_create(&ctx) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}
	if (elk_load_config(ctx, "station.scm") != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}

	elk_device_t* dev = elk_find_device(ctx, 1); /* the device with unit id 1 */

	if (elk_point_on_write(dev, ELK_HOLDING, 2, mode_written, &history) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}

	elk_endpoint_options_t options = elk_endpoint_options_defaults();

	if (elk_endpoint_create(ctx, &options, &server) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}

	while (elk_endpoint_step(server, 100) == ELK_STEP_CONTINUE)
	{
	}

	elk_destroy(ctx);
	return 0;
}
```

```python
# guard.py - serve the pump station, correct what clients write to it, then try it as a client.
import elk

with elk.Context() as ctx:
    history = []            # the last modes a client wrote, oldest first
    last_good = [1]         # the last good mode, put back after a bad write

    def mode_written(access):
        """The on_write callback of the mode: runs after the write was applied."""
        # Only a write that covers holding register 2, the mode, is recorded. access.values are
        # the registers that were stored, starting at access.address.
        if not access.address <= 2 < access.address + access.count:
            return
        mode = access.values[2 - access.address]
        if mode > 2:
            # Not a mode: put the last good one back (a callback cannot refuse the write).
            dev.write("holding", 2, last_good)
            return
        last_good[0] = mode

        # Event log, file 1: record 0 counts the changes, record 1 is the latest mode.
        changes = dev.read_file_records(1, 0, 1)[0] + 1
        dev.write_file_records(1, 0, [changes, mode])

        # Alarm history, FIFO 0: the last 31 modes, oldest first.
        history.append(mode)
        dev.set_fifo(0, history[-31:])

    # A Python callback is attached where the point is declared, so this script builds the
    # device of step 1 in code instead of loading station.scm.
    dev = ctx.add_device(1, "Pump station")
    dev.add_point("holding", 2, "u16", 1, on_write=mode_written)   # the mode

    with ctx.serve(elk.EndpointOptions(port=1502)).start():
        with elk.Client(port=1502, unit=1) as plc:
            # A mode that does not exist is not refused: the callback puts the last good one back.
            plc.write_register(2, 7)
            print("mode after writing 7:", plc.holding(2))

            # A valid one is accepted, then recorded.
            plc.write_register(2, 2)
            plc.write_register(2, 1)

            # File 1, records 0 and 1: (file, first record, number of records).
            print("event log:", plc.read_file_records([(1, 0, 2)])[0])
            print("alarm history:", plc.read_fifo(0))
```

- **Scheme / Bash.** `on-write` is the [action](../config/actions/on-write.md) that runs after a client write was stored. `self` is the value just written; `(var ...)` items are the action's own variables, which keep their value between runs (here `last`, the last good mode). The action stores the check in `bad` first, because putting the value back changes `self`. The counter and the latest mode are other points, written with `set!`. A write of 7 is answered like any accepted write, and the mode reads back as the last good one. The `var` that an action keeps between runs is, in a callback, a variable of your program (here `history`).
- **Callback arguments.** The access passed to a callback is a @ref elk_access_t "elk_access_t" (Python \ref elk::core::Access "Access"): the `kind` (read or write), the target (always the table for a point callback), the table `space`, the first `address`, the `count` and, for a write, the `values` that were stored, starting at that address. A write of several registers can cover the mode register without starting there, which is why the callback computes `2 - address`.
- **C.** @ref elk_point_on_write "elk_point_on_write()" takes the device, the table and address of the point, your function and one pointer, `user`, that elk hands back on every call; the program passes its `history` structure that way. It works on a device loaded from a config file as well as on one built in code.
- **Python.** The callback is a parameter of \ref elk::core::Device::add_point "Device.add_point()": `on_write=mode_written` (and `on_read=...` for the read side). The callback returns nothing; it corrects the device with host calls.
- **Host side.** The callbacks write the records with @ref elk_device_write_file_records "elk_device_write_file_records()" and @ref elk_device_set_fifo "elk_device_set_fifo()" (Python `write_file_records()` and `set_fifo()`). The host fills the stores; a client only reads them, with function codes 0x14 and 0x18.

A callback runs on the thread that serves, with the context locked, so keep it short. An undefined address, a
read-only point or a point that a machine drives answers exception 02 without calling anything. More,
including the read side and the timing rules: [hooks in C](../library/library-hooks.md) and [hooks in
Python](../python/python-hooks.md).

## Try it

The Python script is its own client and prints:

```text
mode after writing 7: [1]
event log: [2, 1]
alarm history: [2, 1]
```

For the Scheme route, start `./elk guard.scm` and use the probe tool (no program is needed):

```bash
./tools/modbus_probe.py write-reg 2 7     # not a mode: the action puts the last good one back
./tools/modbus_probe.py holding 2 1       # still mode 1
./tools/modbus_probe.py write-reg 2 2
./tools/modbus_probe.py write-reg 2 1
./tools/modbus_probe.py input 30 2        # accepted changes, latest mode
```

```text
ok
[1]
ok
ok
[2, 1]
```

The write of 7 is answered like any accepted write: nothing refuses it, and the action puts the last
good mode back, so the next read shows 1. Only the two accepted writes are counted.

For the C route, build `guard.c` and `try_guard.c`, start `./guard` in one terminal and run this client in
another:

```c
/* try_guard.c - a Modbus client that tries the rules of guard.c. */
#include <stdio.h>
#include "elk.h"

int
main(void)
{
	elk_client_t* plc = NULL;
	elk_client_options_t options = elk_client_options_defaults(); /* TCP to 127.0.0.1:1502 */

	if (elk_client_open(&options, &plc) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	/* A mode that does not exist is not refused: the callback puts the last good one back ... */
	elk_client_write_register(plc, 1, 2, 7);

	uint16_t mode = 0;

	elk_client_read_holding_registers(plc, 1, 2, 1, &mode);
	printf("mode after writing 7: %u\n", (unsigned)mode);

	/* ... and a valid one is accepted, then recorded. */
	elk_client_write_register(plc, 1, 2, 2);
	elk_client_write_register(plc, 1, 2, 1);

	/* File 1, records 0 and 1: the event log. */
	uint16_t event_log[2] = { 0, 0 };
	elk_client_file_record_t request = { .file = 1, .record = 0, .length = 2, .values = event_log };

	if (elk_client_read_file_records(plc, 1, &request, 1) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_client_last_error(plc));
		return 1;
	}
	printf("event log: %u changes, latest mode %u\n", (unsigned)event_log[0], (unsigned)event_log[1]);

	/* FIFO 0: the alarm history. */
	uint16_t history[31];
	size_t history_count = 0;

	if (elk_client_read_fifo(plc, 1, 0, history, 31, &history_count) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_client_last_error(plc));
		return 1;
	}
	printf("alarm history:");
	for (size_t i = 0; i < history_count; i++)
		printf(" %u", (unsigned)history[i]);
	printf("\n");

	elk_client_close(plc);
	return 0;
}
```

```text
mode after writing 7: 1
event log: 2 changes, latest mode 1
alarm history: 2 1
```

Only the two accepted writes (mode 2, then mode 1) are in the log and in the history; the write of 7 is
applied and corrected, but it changes no record. Reading file records and FIFO queues from a client is
the same on every route.

## A vendor function code

Some devices answer function codes the standard does not define. This station answers 0x41, "read station
status": the request has one data byte, the block number 1, and the reply is the mode followed by 1 if the
pump runs. In a config, `(function-code ...)` matches the request data against patterns and replies with
fixed bytes, live registers or an echo; C and Python compute the reply in a function.

```scheme
(function-code #x41 "station-status"
  (on "01" (registers input 0 2))   ; block 1: reply with the two input registers 0 and 1, the level
  (on "02" (echo)))                 ; block 2: reply with the request data
```

```c
/* Function code 0x41, "read station status": the request data is one byte, the block number 1.
 * The reply is two bytes: the mode, then 1 if the pump runs and 0 if not. */
static int
status_block(void* user, elk_device_t* dev, uint8_t unit_id, uint8_t function_code,
	     const uint8_t* data, size_t length, uint8_t* reply, size_t reply_capacity,
	     size_t* reply_length)
{
	(void)user;
	(void)unit_id;
	(void)function_code;
	(void)reply_capacity;

	if (length != 1 || data[0] != 1)
		return 3; /* exception 03: only block 1 exists */

	double mode = 0;
	double running = 0;

	elk_device_get_value(dev, ELK_HOLDING, 2, &mode);
	elk_device_get_value(dev, ELK_DISCRETE, 2, &running);
	reply[0] = (uint8_t)mode;
	reply[1] = running != 0 ? 1 : 0;
	*reply_length = 2;
	return 0; /* 0 means "send the reply"; another value is the exception code to answer */
}
```

```python
    def status_block(request):
        """Function code 0x41, "read station status": the request data is one byte, the block
        number 1. The reply is two bytes: the mode, then 1 if the pump runs and 0 if not."""
        if request != b"\x01":
            return 3  # exception 03: only block 1 exists
        mode = int(dev.get_value("holding", 2))
        running = int(dev.get_value("discrete", 2))
        return bytes([mode, running])  # bytes are the reply; an int is the exception code to answer

    dev.add_function_code(0x41, status_block)
```

The Scheme form goes inside the `(device ...)` form. The C function goes above `main()` of `guard.c`, and
this call goes into `main()` of `guard.c` after `dev` is found and before the server is created:

```c
	if (elk_device_add_function_code(dev, 0x41, status_block, NULL) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}
```

The Python function and its `add_function_code()` call go into `guard.py`, before the server is started.
The client side is a raw request: in `try_guard.c`, before `elk_client_close(plc)`:

```c
	/* Ask for status block 1 with function code 0x41; the reply is the mode, then the pump. */
	uint8_t block_number[1] = { 1 };
	uint8_t status[2] = { 0, 0 };
	elk_request_t status_request = {
		.unit = 1, .function_code = 0x41,
		.data = block_number, .data_len = 1,
		.reply = status, .reply_cap = sizeof status,
	};

	if (elk_client_request(plc, &status_request) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_client_last_error(plc));
		return 1;
	}
	printf("status block: mode %u, pump %u\n", (unsigned)status[0], (unsigned)status[1]);
```

and in `guard.py`, after the last `print`:

```python
            # Ask for status block 1 with function code 0x41; the reply is the mode, then the pump.
            reply = plc.request(0x41, b"\x01")
            print("status block:", list(reply))
```

```text
status block: mode 1, pump 0
```

(The Python script prints `status block: [1, 0]`.) The request goes through the same path as any other:
faults, counters and metrics apply. A callback returns 0 (or, in Python, bytes) to answer, an exception
code to refuse, and `ELK_FUNCTION_NO_RESPONSE` (Python `None`) to stay silent. The rules are in
[user-defined function codes](../modbus/user-defined-function-codes.md) and
[`function-code`](../config/device/function-code.md).

## Watching traffic

Two more hooks exist only in C and Python, and a config has no equivalent for rewriting or dropping
frames: a *frame hook* per server shows every frame the server receives and
sends and lets a test rewrite or drop them, and a *connection hook* tells you when a client connects or
leaves. For plain watching, `elk -v` logs every request ([step 6](tutorial-observe.md)). See [hooks in C](../library/library-hooks.md#watching-and-rewriting-frames) and [hooks in
Python](../python/python-hooks.md#watching-and-rewriting-frames). `elk --decode` and
[`elk_decode_frame()`](../modbus/decoding-frames.md) turn captured bytes into text.

## Next

- [Step 5: Break it on purpose](tutorial-faults.md)
