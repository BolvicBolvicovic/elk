# Step 1: Build the device

> **Summary:** Describe the pump station device, with its unit id and a point for every register, coil and record of the table in the tutorial start page, in a config file or in code, and check what you built.

A client sees a device only through four tables of up to 65536 addresses each (coils, discrete inputs,
input registers, holding registers) plus, for the function codes that are not tables, file records and
FIFO queues. Only the points you describe exist: every other address is undefined, and a client that
touches it gets Modbus exception 02 (illegal data address). A device is reached through its unit id, the
address a client puts in its requests.

At the end of this step you have the whole station of the [start page](tutorial-start.md#the-station),
as a file `station.scm` and as a program that builds it in code. The later steps load `station.scm`, so
save it even if you follow the C or Python route.

## Describe the points

Each line below is one point: the table, the first address, the type and the value the point starts with.
A float32 or u32 takes two registers (the high word comes first, the usual layout), so the setpoint
occupies holding 0 and 1 and the mode sits at holding 2. The site name is a string of 8 registers, two
characters each, and read-only: a client that writes it gets exception 02.

```scheme
; station.scm - the pump station: one device with Modbus unit id 1.
; Addresses are protocol addresses, counted from 0: address 0 of the holding table is the
; register a PLC manual calls 40001.

(endpoint "tcp" (transport tcp) (port 1502))

(device "pump-station"
  (id (modbus 1))

  ; Holding registers: a client can read and write them.
  (point "holding-1" (id (modbus (holding 0))) readable writable (type float32) (static 2.5))      ; level setpoint in metres (registers 0 and 1)
  (point "holding-2" (id (modbus (holding 2))) readable writable (type u16) (static 1))            ; mode: 0 off, 1 auto, 2 manual
  (point "holding-3" (id (modbus (holding 10))) readable (type string) (length 8) (static "NORTH-01"))  ; site name

  ; Coil: one bit a client can switch.
  (point "coil-1" (id (modbus (coil 0))) readable writable)                                     ; pump run command, used in manual mode

  ; Discrete inputs: bits a client can only read.
  (point "discrete-1" (id (modbus (discrete 0))) readable)                                 ; high-level alarm
  (point "discrete-2" (id (modbus (discrete 1))) readable)                                 ; low-level alarm
  (point "discrete-3" (id (modbus (discrete 2))) readable)                                 ; pump running

  ; Input registers: measurements a client can only read.
  (point "input-1" (id (modbus (input 0))) readable (type float32) (static 2.5))        ; tank level in metres (registers 0 and 1)
  (point "input-2" (id (modbus (input 2))) readable (type float32) (static 40))         ; outflow in m3/h (registers 2 and 3)
  (point "input-3" (id (modbus (input 4))) readable (type u16) (static 0))              ; motor current in tenths of an ampere
  (point "input-4" (id (modbus (input 10))) readable (type u32) (static 0))             ; pump run time in seconds (registers 10 and 11)

  ; Inlet temperature in degrees C (registers 6 and 7): it moves by itself from 12 to 18 and
  ; back, 0.5 degrees every second, without any code of yours.
  (point "input-5" (id (modbus (input 6))) readable (type float32) (ramp (from 12) (to 18) (step 0.5) (every-ms 1000) (mode bounce)))

  ; Wall clock (registers 20 and 21): seconds since 1 January 1970.
  (point "input-6" (id (modbus (input 20))) readable (type u32) (clock unix))

  ; Event log, read and written with function codes 0x14 and 0x15: file 1 has the records 0 and 1.
  (file 1 (record 0 0 0))

  ; Alarm history, read with function code 0x18: FIFO 0, empty to start with.
  (fifo 0 (values)))
```

```c
/* step1.c - build the pump station in code and print what was built. */
#include <stdio.h>
#include "elk.h"

int
main(void)
{
	elk_t* ctx = NULL;        /* owns everything the library allocates */
	elk_device_t* dev = NULL; /* the pump station, Modbus unit id 1 */

	if (elk_create(&ctx) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}
	if (elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "pump-station", &dev) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}

	/* One entry per point: the table, the first address, the type and the start value.
	 * A float32 or a u32 uses two registers; the string uses 8 registers of two characters. */
	elk_point_t points[] = {
		{ .id = { .modbus = { .space = ELK_HOLDING, .address = 0 } }, .type = ELK_TYPE_F32, .value.as_f32 = 2.5 },  /* setpoint, m */
		{ .id = { .modbus = { .space = ELK_HOLDING, .address = 2 } }, .type = ELK_TYPE_U16, .value.as_u16 = 1 },    /* mode */
		{ .id = { .modbus = { .space = ELK_HOLDING, .address = 10 } }, .type = ELK_TYPE_STRING, .length = 8,
		  .text = "NORTH-01", .read_only = true },                                         /* site name */
		{ .id = { .modbus = { .space = ELK_COIL, .address = 0 } }, .type = ELK_TYPE_BOOL },                  /* run command */
		{ .id = { .modbus = { .space = ELK_DISCRETE, .address = 0 } }, .type = ELK_TYPE_BOOL },              /* high alarm */
		{ .id = { .modbus = { .space = ELK_DISCRETE, .address = 1 } }, .type = ELK_TYPE_BOOL },              /* low alarm */
		{ .id = { .modbus = { .space = ELK_DISCRETE, .address = 2 } }, .type = ELK_TYPE_BOOL },              /* pump running */
		{ .id = { .modbus = { .space = ELK_INPUT, .address = 0 } }, .type = ELK_TYPE_F32, .value.as_f32 = 2.5 },    /* level, m */
		{ .id = { .modbus = { .space = ELK_INPUT, .address = 2 } }, .type = ELK_TYPE_F32, .value.as_f32 = 40 },     /* outflow, m3/h */
		{ .id = { .modbus = { .space = ELK_INPUT, .address = 4 } }, .type = ELK_TYPE_U16, .value.as_u16 = 0 },      /* current, 0.1 A */
		{ .id = { .modbus = { .space = ELK_INPUT, .address = 10 } }, .type = ELK_TYPE_U32, .value.as_u32 = 0 },     /* run seconds */

		/* Inlet temperature in degrees C: it moves by itself from 12 to 18 and back, 0.5 degrees
		 * every second, without any code of yours. */
		{ .id = { .modbus = { .space = ELK_INPUT, .address = 6 } }, .type = ELK_TYPE_F32, .kind = ELK_POINT_RAMP,
		  .ramp = { .from = 12, .to = 18, .step = 0.5, .every_ms = 1000, .mode = ELK_RAMP_BOUNCE } },
		/* Wall clock, seconds since 1 January 1970 (UTC). */
		{ .id = { .modbus = { .space = ELK_INPUT, .address = 20 } }, .type = ELK_TYPE_U32, .kind = ELK_POINT_CLOCK,
		  .clock_field = ELK_CLOCK_UNIX },
	};
	size_t point_count = sizeof points / sizeof points[0];

	for (size_t i = 0; i < point_count; i++)
	{
		if (elk_device_add_point(dev, &points[i]) != ELK_OK)
		{
			fprintf(stderr, "error: %s\n", elk_last_error(ctx));
			return 1;
		}
	}

	/* Event log, read and written with function codes 0x14 and 0x15: file 1 with records 0 and 1,
	 * both starting at 0. Alarm history, read with function code 0x18: FIFO 0, empty. */
	uint16_t event_log[2] = { 0, 0 };

	if (elk_device_add_file_record(dev, 1, 0, 2, event_log) != ELK_OK
	    || elk_device_add_fifo(dev, 0, 0, NULL) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(ctx));
		return 1;
	}

	elk_device_info_t info;

	elk_device_info(dev, &info);
	printf("device \"%s\", unit %u: %u holding, %u input, %u coil, %u discrete points\n",
	       info.name, (unsigned)info.unit_id, (unsigned)info.point_count[ELK_HOLDING],
	       (unsigned)info.point_count[ELK_INPUT], (unsigned)info.point_count[ELK_COIL],
	       (unsigned)info.point_count[ELK_DISCRETE]);

	elk_destroy(ctx);
	return 0;
}
```

```python
# step1.py - build the pump station in code and print what was built.
import elk

with elk.Context() as ctx:                # owns everything; leaving the block releases it
    dev = ctx.add_device(1, "pump-station")  # Modbus unit id 1

    # add_point(table, first address, type, start value)
    dev.add_point("holding", 0, "f32", 2.5)   # level setpoint in metres (registers 0 and 1)
    dev.add_point("holding", 2, "u16", 1)     # mode: 0 off, 1 auto, 2 manual
    dev.add_point("holding", 10, "string", length=8, text="NORTH-01", read_only=True)  # site name
    dev.add_point("coil", 0, "bool", 0)       # pump run command
    dev.add_point("discrete", 0, "bool", 0)   # high-level alarm
    dev.add_point("discrete", 1, "bool", 0)   # low-level alarm
    dev.add_point("discrete", 2, "bool", 0)   # pump running
    dev.add_point("input", 0, "f32", 2.5)     # tank level in metres (registers 0 and 1)
    dev.add_point("input", 2, "f32", 40)      # outflow in m3/h (registers 2 and 3)
    dev.add_point("input", 4, "u16", 0)       # motor current in tenths of an ampere
    dev.add_point("input", 10, "u32", 0)      # pump run time in seconds (registers 10 and 11)


    # Inlet temperature in degrees C: it moves by itself from 12 to 18 and back, 0.5 degrees
    # every second, without any code of yours.
    dev.add_point("input", 6, "f32",
                  ramp={"from": 12, "to": 18, "step": 0.5, "every_ms": 1000, "mode": "bounce"})
    # Wall clock, seconds since 1 January 1970 (UTC).
    dev.add_point("input", 20, "u32", clock="unix")

    # Event log, read and written with function codes 0x14 and 0x15: file 1 with records 0 and 1,
    # both starting at 0.
    dev.add_file_record(1, 0, [0, 0])
    # Alarm history, read with function code 0x18: FIFO 0, empty to start with.
    dev.add_fifo(0, [])

    info = dev.info()
    print(f"device {info.name!r}, unit {info.unit_id}, points per table: {info.point_counts}")
```

- **Scheme / Bash.** A config is a list of entries, each a keyword with values in parentheses, see the [config format](../config/format.md). Text after a `;` is a comment. [`(type ...)`](../config/points/type.md) defaults to `u16`, a point with no behaviour is a static one, and a mapped point without the bare `writable` flag ([points](../config/points/point.md)) refuses client writes.
- **C.** Everything the library allocates belongs to a context: @ref elk_create "elk_create()" makes it and @ref elk_destroy "elk_destroy()" releases it. A point is a @ref elk_point_t "elk_point_t". Fields you leave out are zero, which means a static value of 0; bits need `.type = ELK_TYPE_BOOL`.
- **Python.** `elk.Context` is the context; leaving its `with` block releases everything. The type of a point is a name such as `"f32"`, `"u16"`, `"bool"` or `"string"`, and a wrong name raises `ElkError` with the list of the valid ones.

Overlapping points and addresses above 65535 are rejected.

## Points that move by themselves, and records

The same programs also describe four points that need no code to be alive:

- The inlet temperature (input 6-7) is a *ramp*: it climbs from 12 to 18 degrees in steps of 0.5 every second, then comes back. The value is computed when a client reads it, so nothing of yours has to run ([`ramp`](../config/behaviours/ramp.md)).
- The wall clock (input 20-21) is a *clock* point: the seconds since 1970 ([`clock`](../config/behaviours/clock.md)).
- The event log is *file* 1, with the records 0 and 1. Clients read file records with function code 0x14 and write them with 0x15 ([`file`](../config/device/file.md)).
- The alarm history is the *FIFO* queue 0, which clients read with function code 0x18 ([`fifo`](../config/device/fifo.md)).

Some old meters send the two registers of a float32 low word first; that is a [word order](../config/points/word-order.md) setting of the point, with a [byte order](../config/points/byte-order.md) setting next to it.

## Check what you built

Run the program, or ask `elk` to read the config without opening a port:

```bash
./elk --check=verbose station.scm
```

```text
1 device on 127.0.0.1:1502
  unit 1   pump-station                     coils 1, discrete 3, input 6, holding 3, fault: none
config OK
```

The C program prints this line:

```text
device "pump-station", unit 1: 3 holding, 6 input, 1 coil, 3 discrete points
```

and the Python script this one:

```text
device 'pump-station', unit 1, points per table: {'coil': 1, 'discrete': 3, 'input': 6, 'holding': 3}
```

Plain `--check` prints nothing when the file is valid; a mistake is reported with its file and line, see
[config errors](../config/errors.md). The same facts come from @ref elk_device_info "elk_device_info()"
and \ref elk::core::Device::info "Device.info()".

## Load a config in code

A program does not have to build a device by hand: @ref elk_load_config "elk_load_config()" and
\ref elk::core::Context::load_config "Context.load_config()" add the devices of a config file to a
context. The next steps do this with `station.scm`, so the programs stay short. The host side
(`set_value`, hooks, point callbacks) works on the devices it loads as on the devices it builds; step 3
shows how a program does in its own loop what the machines of a config do, and step 4 how hooks and
point callbacks react to client writes like the actions of a config.

More on the API side: [points in C](../library/library-device.md), [points in Python](../python/python-device.md).

## Next

You now have a device that clients can address, with a point for every register, coil and record of the table. It does not move yet, and nothing serves it. Next, you will serve it and read it back.

- [Step 2: Serve it and read it](tutorial-serve.md)
