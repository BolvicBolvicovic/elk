# Step 4: Guard clients and keep records

> **Summary:** Make the station refuse what the real PLC would refuse, keep an event log and an alarm history that clients can read, and answer a vendor function code: refusals are declared with a range in every route, records and the vendor code come from hooks in C and Python and from point actions and `function` in a config.

In this step we make the station refuse what the real controller refuses, and keep the records a data
logger reads. We do it in three parts: a rule that refuses a bad write, two records that a client can
read back, and a vendor function code the station answers.

Two refusals are declared and need no code:

- A point with a **range** (`(range (min 0) (max 2))` in a config, `.ranged = true` and `.range` in C, `range=(0, 2)` in Python) refuses a Modbus write that would leave it outside its limits with exception 03 (illegal data value), and nothing of that request is written. The mode of the station has one since step 1.
- A point with `(access read-only)` refuses every client write with exception 02 (illegal data address), like the site name.

The records need code. In C and Python, *hooks*, functions of your program that elk calls on a Modbus
client request, cover them. This step uses the *written hook*, which runs after a client write was
accepted and stored. Hooks see only what a Modbus client does: your own `set_value` and `write` calls
(step 3) never call them. A config holds no code of yours, so its route uses actions instead, as the
example below shows.

## Refuse writes and record them

The station of this step has one rule and two records:

- A write of the mode (holding 2) with a value above 2 is refused with exception 03 (illegal data value). That is the range of the `mode` point, which `station.scm` has had since step 1.
- After an accepted write of the mode, the event log (file 1) holds the number of mode changes in record 0 and the latest mode in record 1, and the alarm history (FIFO 0) holds the last modes, up to 31 of them.

The C and Python programs below load `station.scm` of step 2 and then play both the station and a client
that tries it. For the C route the client is a second program, `try_guard.c`. The config route cannot
write the two records (see the table after the example), so its station, `guard.scm`, keeps the number of accepted
mode changes and the latest mode in two more input registers, 30 and 31, in place of the file and the
FIFO, with an action.

```scheme
; guard.scm - the pump station of step 2, with the mode counted by an action.
; Addresses are protocol addresses, counted from 0: address 0 of the holding table is the
; register a PLC manual calls 40001.

(endpoint "tcp" (port 1502))

(device "pump-station"
  (id (modbus 1))
  (note "A tank, one pump and their alarms, as the SCADA of the site sees them")

  ; Holding registers: a client can read and write them.
  (point "level-setpoint" (id (modbus (holding 0))) (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode (registers 0 and 1)"))
  (point "mode" (id (modbus (holding 2))) (type u16) (static 1)
    (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual")
    (on-write
      (set! (input 30) (+ (input 30) 1))
      (set! (input 31) self)))
  (point "site-name" (id (modbus (holding 10))) (type string) (length 8) (static "NORTH-01")
    (note "8 registers of two characters, read-only") (access read-only))

  ; Coil: one bit a client can switch.
  (point "run-command" (id (modbus (coil 0)))
    (note "starts and stops the pump in manual mode"))

  ; Discrete inputs: bits a client can only read.
  (point "high-level-alarm" (id (modbus (discrete 0))))
  (point "low-level-alarm" (id (modbus (discrete 1))))
  (point "pump-running" (id (modbus (discrete 2))))

  ; Input registers: measurements a client can only read.
  (point "tank-level" (id (modbus (input 0))) (type float32) (static 2.5)
    (unit "m") (note "registers 0 and 1"))
  (point "outflow" (id (modbus (input 2))) (type float32) (static 40)
    (unit "m3/h") (note "registers 2 and 3"))
  (point "motor-current" (id (modbus (input 4))) (type u16) (static 0)
    (note "tenths of an ampere"))
  (point "run-seconds" (id (modbus (input 10))) (type u32) (static 0)
    (unit "s") (note "pump run time, registers 10 and 11"))

  ; Moves by itself, without any code of yours: from 12 to 18 and back, 0.5 degrees per second.
  (point "inlet-temperature" (id (modbus (input 6))) (type float32)
    (ramp (from 12) (to 18) (step 0.5) (every-ms 1000) (mode bounce))
    (unit "degC") (note "registers 6 and 7"))

  ; Seconds since 1 January 1970.
  (point "wall-clock" (id (modbus (input 20))) (type u32) (clock unix)
    (note "registers 20 and 21"))

  ; The mode changes of the action above: how many were accepted, and the latest mode.
  (point "mode-changes" (id (modbus (input 30))) (type u16) (static 0)
    (note "accepted writes of the mode, counted by the on-write action"))
  (point "latest-mode" (id (modbus (input 31))) (type u16) (static 1)
    (note "mode written last, kept by the on-write action"))

  ; Event log, read and written with function codes 0x14 and 0x15: file 1 has the records 0 and 1.
  (file 1 (record 0 0 0))

  ; Alarm history, read with function code 0x18: FIFO 0, empty to start with.
  (fifo 0 (values)))
```

```c
/* guard.c - serve the pump station and keep the records of what clients write to it. */
#include <stdio.h>
#include <string.h>
#include "elk.h"

/* The last modes a client wrote, kept by the program and handed to the hook as `user`. */
struct mode_history
{
	uint16_t modes[31]; /* oldest first; a FIFO holds at most 31 values */
	size_t count;       /* how many of them are used */
};

/* Runs after a client write was accepted and stored. A write of a mode outside 0..2 never gets
 * here: the range of the mode point in station.scm refused it with exception 03. */
static uint8_t
record_mode_change(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	struct mode_history* history = user;

	/* Only a write that covers holding register 2, the mode, is recorded. `values` are the
	 * registers that were stored, starting at access->payload.table.address. */
	if (access->target != ELK_TARGET_TABLE
	    || access->payload.table.space != ELK_MODBUS_HOLDING
	    || access->payload.table.address > 2
	    || access->payload.table.address + access->payload.table.count <= 2)
		return 0;

	uint16_t mode = access->payload.table.values[2 - access->payload.table.address];

	/* Event log, file 1: record 0 counts the changes, record 1 is the latest mode. */
	uint16_t event_log[2] = { 0, 0 };

	elk_device_read_file_records(ctx, device, 1, 0, 2, event_log);
	event_log[0] += 1;
	event_log[1] = mode;
	elk_device_write_file_records(ctx, device, 1, 0, 2, event_log);

	/* Alarm history, FIFO 0: the last 31 modes, oldest first. */
	if (history->count == 31)
	{
		memmove(history->modes, history->modes + 1, 30 * sizeof history->modes[0]);
		history->count = 30;
	}
	history->modes[history->count] = mode;
	history->count += 1;
	elk_device_set_fifo(ctx, device, 0, (uint16_t)history->count, history->modes);
	return 0;
}

int
main(void)
{
	elk_t* ctx = NULL;
	const char* server = NULL;
	struct mode_history history = { .count = 0 };

	elk_t* config = NULL;	/* reads the file: what it returns lives in this context */
	elk_options_t loaded;

	if (elk_create(&config) != ELK_OK
	    || elk_load_config(config, ELK_CONFIG_FILE, "station.scm", &loaded) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(config));
		return 1;
	}

	/* Build the context from it: the device and the endpoint of station.scm (Modbus TCP on
	 * 127.0.0.1:1502). */
	if (elk_build(&loaded, &ctx) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	const char* device = "pump-station"; /* the one device of station.scm */

	if (elk_set_hook(ctx, &(elk_hook_t){ .device = device, .phase = ELK_HOOK_AFTER_WRITE,
			       .fn = record_mode_change, .user = &history }) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}

	server = "tcp";	/* the id of the (endpoint ...) form */

	while (elk_step(ctx, 100) == ELK_OK)
	{
	}

	elk_destroy(ctx);
	elk_destroy(config);
	return 0;
}
```

```python
# guard.py - serve the pump station, keep the records of what clients write, then try it as a client.
import elk

with elk.Context.build(elk.load_config("station.scm")) as ctx:
    dev = ctx.find_device(1)  # the device with unit id 1
    history = []              # the last modes a client wrote, oldest first

    def record_mode_change(access):
        """Runs after a client write was accepted and stored. A write of a mode outside 0..2 never
        gets here: the range of the mode point in station.scm refused it with exception 03."""
        # Only a write that covers holding register 2, the mode, is recorded. access.values are the
        # registers that were stored, starting at access.address.
        if access.space != elk.Space.HOLDING or not access.address <= 2 < access.address + access.count:
            return
        mode = access.values[2 - access.address]

        # Event log, file 1: record 0 counts the changes, record 1 is the latest mode.
        changes = dev.read_file_records(1, 0, 1)[0] + 1
        dev.write_file_records(1, 0, [changes, mode])

        # Alarm history, FIFO 0: the last 31 modes, oldest first.
        history.append(mode)
        dev.set_fifo(0, history[-31:])

    dev.set_written_hook(record_mode_change)

    with ctx.endpoints[0].start():
        with elk.Client(port=1502, unit=1) as plc:
            # A mode that does not exist is refused with exception 03 ...
            try:
                plc.write("holding", 2, "u16", 7)
            except elk.ModbusException as exc:
                print("mode 7 refused: exception", exc.code)

            # ... and a valid one is accepted, then recorded.
            plc.write("holding", 2, "u16", 2)
            plc.write("holding", 2, "u16", 1)

            # File 1, records 0 and 1: (file, first record, number of records).
            print("event log:", plc.read_file_records([(1, 0, 2)])[0])
            print("alarm history:", plc.read_fifo(0))
```

- **Scheme / Bash.** `(range (min 0) (max 2))` is the whole rule: a write of 7 is answered with exception 03 and the mode keeps its value ([range](../config/points/point.md)). `on-write` is the [action](../config/actions/on-write.md) that runs after an accepted client write was stored, so the refused write of 7 is not counted. `self` is the value just written; the counter and the latest mode are other points, written with `set!`. The records of the C and Python routes have no equivalent here, which is why the config keeps two numbers in input registers 30 and 31.
- **Hook arguments.** The access passed to a hook is a @ref elk_access_t "elk_access_t" (Python \ref elk::core::Access "Access"): the `kind` (read or write), the `target` (a table, a file record, a FIFO), in `payload.table` the `space`, the first `address`, the `count` and, for a write, the `values` that are about to be stored, starting at that address. A write of several registers can cover the mode register without starting there, which is why the hook computes `2 - address`.
- **C.** @ref elk_set_hook "elk_set_hook()" with `ELK_HOOK_AFTER_WRITE` takes your function and one pointer, `user`, that elk hands back on every call; the program passes its `history` structure that way. The same call with `ELK_HOOK_BEFORE_READ` or `ELK_HOOK_BEFORE_WRITE` is its counterpart for a rule a range cannot express: the hook returns `uint8_t`, 0 or an exception code. The range of the mode is part of the point of `station.scm`; a C program that builds its points in code gives `elk_point_t` the type `ELK_TYPE_U16`, `.ranged = true` and a `.range`, as in step 1.
- **Python.** \ref elk::core::Device::set_written_hook "Device.set_written_hook()" takes any function that accepts an `Access`; \ref elk::core::Device::set_access_hook "Device.set_access_hook()" takes one that returns `None` or an exception code, for a rule a range cannot express.
- **Host side.** The hooks write the records with @ref elk_device_write_file_records "elk_device_write_file_records()" and @ref elk_device_set_fifo "elk_device_set_fifo()" (Python `write_file_records()` and `set_fifo()`). The host fills the stores; a client only reads them, with function codes 0x14 and 0x18.

A hook runs on the thread that serves, with the context locked, so keep it short. An undefined address, a
read-only point or a point that a machine drives answers exception 02 without calling the hook, and a write
outside a range answers exception 03 before the written hook runs. More,
including the per-point `on_read`/`on_write` callbacks — which run next to a point's actions but,
unlike the access hook, cannot refuse a request — and the hooks for file records and FIFO reads:
[hooks in C](../library/library-hooks.md) and [hooks in
Python](../library/library-hooks.md).

### Hooks and actions side by side

A config has no hooks. What it has instead is
[point actions](../config/actions/index.md): statements attached to a point with `on-read` and `on-write`
that run when a client reads or writes it. They cover part of what the hooks do here, and the page says
where they stop:

| | Hooks (C, Python) | Actions (config) |
|---|---|---|
| Refuse a write with exception 03 when the value is outside limits | not needed: a range does it | not needed: a range does it |
| Refuse a write with an exception code of your choice, from any rule | yes, the access hook | no: an action runs after the write was stored and can only put another value back |
| React after an accepted write | yes, the written hook | yes, `on-write` |
| Write other points | yes | yes, with `set!` |
| Write file records and FIFO queues | yes | no: statements reach points and variables only |
| Plain refusal of every write | no need | a mapped point with `(access read-only)`, exception 02 |

## Try it

The Python script is its own client and prints:

```text
mode 7 refused: exception 3
event log: [2, 1]
alarm history: [2, 1]
```

For the Scheme route, start `./elk guard.scm` and use the probe tool (no program is needed):

```bash
./tools/modbus_probe.py write-reg 2 7     # not a mode: the range refuses it
./tools/modbus_probe.py holding 2 1       # still mode 1
./tools/modbus_probe.py write-reg 2 2
./tools/modbus_probe.py write-reg 2 1
./tools/modbus_probe.py input 30 2        # accepted changes, latest mode
```

```text
error: exception 0x03: illegal data value
[1]
ok
ok
[2, 1]
```

The write of 7 is refused with exception 03, like the access hook of a C or Python program would, and
only the two accepted writes are counted.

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
	elk_client_options_t options = { 0 }; /* TCP to 127.0.0.1:1502 */

	if (elk_client_open(&options, &plc) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	/* A mode that does not exist is refused with exception 03 ... */
	elk_target_t mode = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 2), .type = ELK_TYPE_U16 };

	if (elk_client_write(plc, &mode, &ELK_U16(7)) != ELK_OK)
		printf("mode 7 refused: exception %u\n", (unsigned)elk_modbus_last_exception(plc));

	/* ... and a valid one is accepted, then recorded. */
	elk_client_write(plc, &mode, &ELK_U16(2));
	elk_client_write(plc, &mode, &ELK_U16(1));

	/* File 1, records 0 and 1: the event log. */
	uint16_t event_log[2] = { 0, 0 };
	elk_modbus_client_file_record_t record = { .file = 1, .record = 0, .count = 2, .values = event_log };
	elk_modbus_request_t request = { .unit = 1, .kind = ELK_MODBUS_REQUEST_READ_FILE_RECORDS,
	                                 .payload.file_records = { &record, 1 } };

	if (elk_modbus_request(plc, &request) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_client_last_error(plc));
		return 1;
	}
	printf("event log: %u changes, latest mode %u\n", (unsigned)event_log[0], (unsigned)event_log[1]);

	/* FIFO 0: the alarm history. */
	uint16_t history[31];
	size_t history_count = 0;

	elk_modbus_request_t fifo = { .unit = 1, .kind = ELK_MODBUS_REQUEST_READ_FIFO,
	                              .payload.read_fifo = { .address = 0, .values = history, .values_capacity = 31 } };

	if (elk_modbus_request(plc, &fifo) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_client_last_error(plc));
		return 1;
	}
	history_count = fifo.payload.read_fifo.count;
	printf("alarm history:");
	for (size_t i = 0; i < history_count; i++)
		printf(" %u", (unsigned)history[i]);
	printf("\n");

	elk_client_close(plc);
	return 0;
}
```

```text
mode 7 refused: exception 3
event log: 2 changes, latest mode 1
alarm history: 2 1
```

The refused write of 7 is not counted: only the two accepted writes (mode 2, then mode 1) are in the log
and in the history. Reading file records and FIFO queues from a client is the same on every route; with
the `modbus_probe.py` tool you can see the refusal (`./tools/modbus_probe.py write-reg 2 7` prints `error:
exception 0x03: illegal data value`).

## A vendor function code

Some devices answer function codes the standard does not define. This station answers 0x41, "read station
status": the request has one data byte, the block number 1, and the reply is the mode followed by 1 if the
pump runs. In a config, `(function ...)` matches the request data against patterns and replies with
fixed bytes, live registers or an echo; C and Python compute the reply in a function.

```scheme
(function "station-status"
  (id (modbus #x41))
  (on (modbus "01") (registers input 0 2))   ; block 1: reply with the two input registers 0 and 1, the level
  (on (modbus "02") (echo)))                 ; block 2: reply with the request data
```

```c
/* Function code 0x41, "read station status": the request data is one byte, the block number 1.
 * The reply is two bytes: the mode, then 1 if the pump runs and 0 if not. */
static void
status_block(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	(void)user;

	if (call->payload.modbus.size != 1 || call->payload.modbus.data[0] != 1)
	{
		reply->kind = ELK_REPLY_MODBUS_EXCEPTION; /* exception 03: only block 1 exists */
		reply->modbus_exception = 3;
		return;
	}

	elk_value_t mode = { 0 };
	elk_value_t running = { 0 };

	elk_device_read(ctx, device, "mode", &mode);
	elk_device_read(ctx, device, "pump-running", &running);
	reply->data[0] = (uint8_t)mode.value.as_u16;
	reply->data[1] = running.value.as_bool ? 1 : 0;
	reply->size = 2; /* the default kind, ELK_REPLY_DATA, sends the reply */
}
```

```python
    def status_block(call):
        """Function code 0x41, "read station status": the request data is one byte, the block
        number 1. The reply is two bytes: the mode, then 1 if the pump runs and 0 if not."""
        if call.modbus.data != b"\x01":
            return 3  # exception 03: only block 1 exists
        mode = int(dev.get_value("mode"))
        running = int(dev.get_value("pump-running"))
        return bytes([mode, running])  # bytes are the reply; an int is the exception code to answer

    dev.add_function("status-block", status_block, modbus=0x41)
```

The Scheme form goes inside the `(device ...)` form. The C function goes above `main()` of `guard.c`, and
this call goes into `main()` of `guard.c` after `device` is found and before the written hook is set:

```c
	if (elk_device_add_function(ctx, device, &(elk_function_t){ .name = "status-block", .id.modbus = 0x41,
	                                                  .fn = status_block }) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}
```

The Python function and its `add_function()` call go into `guard.py` before `dev.set_written_hook(record_mode_change)`.
The client side is a raw request: in `try_guard.c`, before `elk_client_close(plc)`:

```c
	/* Ask for status block 1 with function code 0x41; the reply is the mode, then the pump. */
	uint8_t block_number[1] = { 1 };
	uint8_t status[2] = { 0, 0 };
	elk_modbus_request_t status_request = {
		.unit = 1, .kind = ELK_MODBUS_REQUEST_RAW,
		.payload.raw = { .function_code = 0x41, .data = block_number, .data_size = 1,
		                 .reply = status, .reply_capacity = sizeof status },
	};

	if (elk_modbus_request(plc, &status_request) != ELK_OK)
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
faults, counters and metrics apply. A C callback sets `reply->size` (in Python it returns bytes) to answer, `ELK_REPLY_MODBUS_EXCEPTION`
with a code to refuse (in Python an int), and `ELK_REPLY_NONE` (Python `None`) to stay silent. The rules are in
[functions](../modbus/user-defined-function-codes.md) and
[`function`](../config/device/function.md).

## Next

The station now refuses what the real controller refuses, and it keeps the records a data logger reads. What is left is to make it fail on purpose, because a client that only ever sees a perfect device is not tested.

- [Step 5: Break it on purpose](tutorial-faults.md)
