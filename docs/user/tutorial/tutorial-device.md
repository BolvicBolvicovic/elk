# Step 1: Build the device

> **Summary:** Describe the pump station device as data, with its unit id and a named point for every register, coil and record of the table in the tutorial start page, in a config file or in code, and check what you built.

In this step we describe the pump station as data and check what we built. At the end you have the whole
station of the [start page](tutorial-start.md#the-station) as a file `station.scm`, and as a program that
builds it in code. The later steps load `station.scm`, so save it even if you follow the C or Python route.

A client sees a device only through four tables of up to 65536 addresses each (coils, discrete inputs,
input registers, holding registers) plus, for the function codes that are not tables, file records and
FIFO queues. Only the points we describe exist: every other address is undefined, and a client that
touches it gets Modbus exception 02 (illegal data address). A device is reached through its unit id, the
address a client puts in its requests.

All three routes describe the station rather than assemble it: we write down what exists, and elk builds
it. That is why every point has a *name* that says what it is, such as `tank-level`, and a *note* and a
*unit* for the details a person needs, instead of a name made of its address and a comment next to it.
The name, the unit and the note travel with the point: the terminal UI, the web UI and the host API show
them, a comment is lost.

## Start with one point

Let's begin with the smallest station that elk accepts: one device with Modbus unit id 1 and one point, the
level setpoint. In the config route we save this as `station.scm`; in C and Python the same description is
data that we hand to elk, and the program prints what elk built.

```scheme
(endpoint "tcp" (transport tcp) (port 1502))

(device "pump-station"
  (id (modbus 1))
  (point "level-setpoint" (id (modbus (holding 0))) readable writable (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode (registers 0 and 1)")))
```

```c
/* step1.c */
#include <stdio.h>
#include "elk.h"

static const elk_point_t points[] = {
	{ .name = "level-setpoint", .id = { .modbus = { ELK_HOLDING, 0 } },
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .readable = true,
	  .unit = "m", .note = "level the pump holds in auto mode (registers 0 and 1)" },
};

static const elk_device_options_t devices[] = {
	{
		.name = "pump-station",
		.id = { .modbus = { .address = 1 } },
		.points = points, .point_count = sizeof points / sizeof points[0],
	},
};

int
main(void)
{
	const elk_options_t options = { .devices = devices, .device_count = 1 };
	elk_t* ctx = NULL;
	elk_device_info_t info;

	if (elk_build(&ctx, &options) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}
	elk_device_info(elk_device_at(ctx, 0), &info);
	printf("device \"%s\", unit %u: %u holding, %u input, %u coil, %u discrete points\n",
	       info.name, (unsigned)info.unit_id, (unsigned)info.point_count[ELK_HOLDING],
	       (unsigned)info.point_count[ELK_INPUT], (unsigned)info.point_count[ELK_COIL],
	       (unsigned)info.point_count[ELK_DISCRETE]);
	elk_destroy(ctx);
	return 0;
}
```

```python
# step1.py
import elk

points = [
    {"name": "level-setpoint", "modbus": ("holding", 0), "type": "f32", "value": 2.5,
     "readable": True, "writable": True,
     "unit": "m", "note": "level the pump holds in auto mode (registers 0 and 1)"},
]

station = elk.BuildDevice(name="pump-station", ids=1, points=points)

with elk.Context.build(elk.BuildDesc(devices=[station])) as ctx:
    info = ctx.devices[0].info()
    print(f"device {info.name!r}, unit {info.unit_id}, points per table: {info.point_counts}")
```

Now we check what we built. The config route asks `elk` to read the file without opening a port; the C and
Python programs run and print one line.

```bash
./elk --check=verbose station.scm
```

```text
[tcp] 1 device on 127.0.0.1:1502
  unit 1   pump-station                     coils 0, discrete 0, input 0, holding 1, fault: none
config OK
```

```text
device "pump-station", unit 1: 1 holding, 0 input, 0 coil, 0 discrete points
device 'pump-station', unit 1, points per table: {'coil': 0, 'discrete': 0, 'input': 0, 'holding': 1}
```

The first block is the config's check, the second the line of the C program and then of the Python script.

Three parts of the point matter. The unit id is 1. The point has a name, a place, `(holding 0)`, which is
address 0 of the holding table, and a start value, 2.5. A float32 takes two registers (the high word comes
first, the usual layout), so the setpoint occupies holding 0 and 1. `readable` lets a client read the point
and `writable` lets it change it; without them a mapped point refuses client reads and writes. (In C a
holding register or coil accepts writes unless the point says `.read_only = true`.)

The endpoint has no `address`, and the output shows where it listens anyway: `127.0.0.1` is the default,
so only this computer can connect.

## Add the holding registers and the coil

The mode comes next, at holding 2, right after the setpoint. A range makes the device refuse a client that
writes anything but 0, 1 or 2. The site name is a string of 8 registers, two characters each, and
read-only: a client that writes it gets exception 02. The run command is a coil, a bit a client can switch.
We add these entries to the device, after the setpoint:

```scheme
  (point "mode" (id (modbus (holding 2))) readable writable (type u16) (static 1)
    (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual"))
  (point "site-name" (id (modbus (holding 10))) readable (type string) (length 8) (static "NORTH-01")
    (note "8 registers of two characters, read-only"))
  (point "run-command" (id (modbus (coil 0))) readable writable
    (note "starts and stops the pump in manual mode"))
```

```c
	{ .name = "mode", .id = { .modbus = { ELK_HOLDING, 2 } },
	  .type = ELK_TYPE_U16 | ELK_RANGED, .range.as_u16 = { .min = 0, .max = 2, .start = 1 },
	  .readable = true, .note = "0 off, 1 auto, 2 manual" },
	{ .name = "site-name", .id = { .modbus = { ELK_HOLDING, 10 } },
	  .type = ELK_TYPE_STRING, .length = 8, .text = "NORTH-01", .readable = true, .read_only = true,
	  .note = "8 registers of two characters, read-only" },
	{ .name = "run-command", .id = { .modbus = { ELK_COIL, 0 } },
	  .type = ELK_TYPE_BOOL, .readable = true,
	  .note = "starts and stops the pump in manual mode" },
```

```python
    {"name": "mode", "modbus": ("holding", 2), "type": "u16", "value": 1, "range": (0, 2),
     "readable": True, "writable": True,
     "note": "0 off, 1 auto, 2 manual"},
    {"name": "site-name", "modbus": ("holding", 10), "type": "string", "length": 8, "text": "NORTH-01",
     "readable": True,
     "note": "8 registers of two characters, read-only"},
    {"name": "run-command", "modbus": ("coil", 0), "type": "bool",
     "readable": True, "writable": True,
     "note": "starts and stops the pump in manual mode"},
```

Run the check again. The counts follow what we added: three holding points and one coil.

```text
  unit 1   pump-station                     coils 1, discrete 0, input 0, holding 3, fault: none
device "pump-station", unit 1: 3 holding, 0 input, 1 coil, 0 discrete points
device 'pump-station', unit 1, points per table: {'coil': 1, 'discrete': 0, 'input': 0, 'holding': 3}
```

## Add the measurements and the alarms

A client can only read the rest: three alarm bits (discrete inputs) and four measurements (input
registers). The shape is the same, only the table changes, and there is no `writable`:

```scheme
  (point "high-level-alarm" (id (modbus (discrete 0))) readable)
  (point "low-level-alarm" (id (modbus (discrete 1))) readable)
  (point "pump-running" (id (modbus (discrete 2))) readable)

  (point "tank-level" (id (modbus (input 0))) readable (type float32) (static 2.5)
    (unit "m") (note "registers 0 and 1"))
  (point "outflow" (id (modbus (input 2))) readable (type float32) (static 40)
    (unit "m3/h") (note "registers 2 and 3"))
  (point "motor-current" (id (modbus (input 4))) readable (type u16) (static 0)
    (note "tenths of an ampere"))
  (point "run-seconds" (id (modbus (input 10))) readable (type u32) (static 0)
    (unit "s") (note "pump run time, registers 10 and 11"))
```

```c
	{ .name = "high-level-alarm", .id = { .modbus = { ELK_DISCRETE, 0 } },
	  .type = ELK_TYPE_BOOL, .readable = true },
	{ .name = "low-level-alarm", .id = { .modbus = { ELK_DISCRETE, 1 } },
	  .type = ELK_TYPE_BOOL, .readable = true },
	{ .name = "pump-running", .id = { .modbus = { ELK_DISCRETE, 2 } },
	  .type = ELK_TYPE_BOOL, .readable = true },

	{ .name = "tank-level", .id = { .modbus = { ELK_INPUT, 0 } },
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .readable = true,
	  .unit = "m", .note = "registers 0 and 1" },
	{ .name = "outflow", .id = { .modbus = { ELK_INPUT, 2 } },
	  .type = ELK_TYPE_F32, .value.as_f32 = 40, .readable = true,
	  .unit = "m3/h", .note = "registers 2 and 3" },
	{ .name = "motor-current", .id = { .modbus = { ELK_INPUT, 4 } },
	  .type = ELK_TYPE_U16, .readable = true,
	  .note = "tenths of an ampere" },
	{ .name = "run-seconds", .id = { .modbus = { ELK_INPUT, 10 } },
	  .type = ELK_TYPE_U32, .readable = true,
	  .unit = "s", .note = "pump run time, registers 10 and 11" },
```

```python
    {"name": "high-level-alarm", "modbus": ("discrete", 0), "type": "bool", "readable": True},
    {"name": "low-level-alarm", "modbus": ("discrete", 1), "type": "bool", "readable": True},
    {"name": "pump-running", "modbus": ("discrete", 2), "type": "bool", "readable": True},

    {"name": "tank-level", "modbus": ("input", 0), "type": "f32", "value": 2.5, "readable": True,
     "unit": "m", "note": "registers 0 and 1"},
    {"name": "outflow", "modbus": ("input", 2), "type": "f32", "value": 40, "readable": True,
     "unit": "m3/h", "note": "registers 2 and 3"},
    {"name": "motor-current", "modbus": ("input", 4), "type": "u16", "readable": True,
     "note": "tenths of an ampere"},
    {"name": "run-seconds", "modbus": ("input", 10), "type": "u32", "readable": True,
     "unit": "s", "note": "pump run time, registers 10 and 11"},
```

```text
  unit 1   pump-station                     coils 1, discrete 3, input 4, holding 3, fault: none
device "pump-station", unit 1: 3 holding, 4 input, 1 coil, 3 discrete points
device 'pump-station', unit 1, points per table: {'coil': 1, 'discrete': 3, 'input': 4, 'holding': 3}
```

## Add what moves by itself and the records

Two more points need no code to be alive, and two more entries are records instead of points:

```scheme
  ; From 12 to 18 and back, 0.5 degrees per second.
  (point "inlet-temperature" (id (modbus (input 6))) readable (type float32)
    (ramp (from 12) (to 18) (step 0.5) (every-ms 1000) (mode bounce))
    (unit "degC") (note "registers 6 and 7"))

  ; Seconds since 1 January 1970.
  (point "wall-clock" (id (modbus (input 20))) readable (type u32) (clock unix)
    (note "registers 20 and 21"))

  ; Event log: file 1 has the records 0 and 1. Alarm history: FIFO 0, empty to start with.
  (file 1 (record 0 0 0))
  (fifo 0 (values)))
```

```c
	/* In the points array: from 12 to 18 and back, 0.5 degrees per second. */
	{ .name = "inlet-temperature", .id = { .modbus = { ELK_INPUT, 6 } },
	  .type = ELK_TYPE_F32, .readable = true,
	  .kind = ELK_POINT_RAMP,
	  .ramp = { .from = 12, .to = 18, .step = 0.5, .every_ms = 1000, .mode = ELK_RAMP_BOUNCE },
	  .unit = "degC", .note = "registers 6 and 7" },
	/* Seconds since 1 January 1970 (UTC). */
	{ .name = "wall-clock", .id = { .modbus = { ELK_INPUT, 20 } },
	  .type = ELK_TYPE_U32, .readable = true,
	  .kind = ELK_POINT_CLOCK, .clock_field = ELK_CLOCK_UNIX,
	  .note = "registers 20 and 21" },

	/* Next to the points array: the event log, file 1 with the records 0 and 1, and the alarm history,
	 * FIFO 0, empty to start with. The device options get .file_records and .fifos. */
	static const uint16_t event_log[] = { 0, 0 };
	static const elk_file_record_t files[] = {
		{ .file = 1, .record = 0, .count = 2, .values = event_log },
	};
	static const elk_fifo_t fifos[] = {
		{ .address = 0, .count = 0 },
	};
```

```python
    # In the points list: from 12 to 18 and back, 0.5 degrees per second.
    {"name": "inlet-temperature", "modbus": ("input", 6), "type": "f32", "readable": True,
     "ramp": {"from": 12, "to": 18, "step": 0.5, "every_ms": 1000, "mode": "bounce"},
     "unit": "degC", "note": "registers 6 and 7"},
    # Seconds since 1 January 1970 (UTC).
    {"name": "wall-clock", "modbus": ("input", 20), "type": "u32", "readable": True,
     "clock": "unix", "note": "registers 20 and 21"},

    # In the BuildDevice: the event log, file 1 with the records 0 and 1, and the alarm history, FIFO 0.
    #     file_records=[(1, 0, [0, 0])],
    #     fifos=[(0, [])],
```

The inlet temperature is a *ramp*: it climbs in steps of 0.5 every second, then comes back, and the value
is computed when a client reads it, so nothing of yours has to run ([`ramp`](../config/behaviours/ramp.md)).
The wall clock is a *clock* point ([`clock`](../config/behaviours/clock.md)). The event log is *file* 1,
which clients read with function code 0x14 and write with 0x15 ([`file`](../config/device/file.md)). The
alarm history is the *FIFO* queue 0, which clients read with function code 0x18
([`fifo`](../config/device/fifo.md)). Some old meters send the two registers of a float32 low word first;
that is a [word order](../config/points/word-order.md) setting of the point, with a
[byte order](../config/points/byte-order.md) setting next to it.

## The whole station

Here is everything together, as one file per route. The config is the `station.scm` that the later steps load,
so save it even if you follow the C or Python route. The C and Python programs hold the same description as data,
entry for entry, build it and print what was built.

```scheme
; station.scm - the pump station: one device with Modbus unit id 1.
; Addresses are protocol addresses, counted from 0: address 0 of the holding table is the
; register a PLC manual calls 40001.

(endpoint "tcp" (transport tcp) (port 1502))

(device "pump-station"
  (id (modbus 1))
  (note "A tank, one pump and their alarms, as the SCADA of the site sees them")

  ; Holding registers: a client can read and write them.
  (point "level-setpoint" (id (modbus (holding 0))) readable writable (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode (registers 0 and 1)"))
  (point "mode" (id (modbus (holding 2))) readable writable (type u16) (static 1)
    (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual"))
  (point "site-name" (id (modbus (holding 10))) readable (type string) (length 8) (static "NORTH-01")
    (note "8 registers of two characters, read-only"))

  ; Coil: one bit a client can switch.
  (point "run-command" (id (modbus (coil 0))) readable writable
    (note "starts and stops the pump in manual mode"))

  ; Discrete inputs: bits a client can only read.
  (point "high-level-alarm" (id (modbus (discrete 0))) readable)
  (point "low-level-alarm" (id (modbus (discrete 1))) readable)
  (point "pump-running" (id (modbus (discrete 2))) readable)

  ; Input registers: measurements a client can only read.
  (point "tank-level" (id (modbus (input 0))) readable (type float32) (static 2.5)
    (unit "m") (note "registers 0 and 1"))
  (point "outflow" (id (modbus (input 2))) readable (type float32) (static 40)
    (unit "m3/h") (note "registers 2 and 3"))
  (point "motor-current" (id (modbus (input 4))) readable (type u16) (static 0)
    (note "tenths of an ampere"))
  (point "run-seconds" (id (modbus (input 10))) readable (type u32) (static 0)
    (unit "s") (note "pump run time, registers 10 and 11"))

  ; Moves by itself, without any code of yours: from 12 to 18 and back, 0.5 degrees per second.
  (point "inlet-temperature" (id (modbus (input 6))) readable (type float32)
    (ramp (from 12) (to 18) (step 0.5) (every-ms 1000) (mode bounce))
    (unit "degC") (note "registers 6 and 7"))

  ; Seconds since 1 January 1970.
  (point "wall-clock" (id (modbus (input 20))) readable (type u32) (clock unix)
    (note "registers 20 and 21"))

  ; Event log, read and written with function codes 0x14 and 0x15: file 1 has the records 0 and 1.
  (file 1 (record 0 0 0))

  ; Alarm history, read with function code 0x18: FIFO 0, empty to start with.
  (fifo 0 (values)))
```

```c
/* step1.c - describe the pump station as data, build it and print what was built. */
#include <stdio.h>
#include "elk.h"

/* One entry per point, like the (point ...) forms of station.scm: the name, the table and the
 * first address, the type, the start value and what a person reading the register map needs.
 * The access flags: readable lets a client read it; a holding register or coil is writable
 * unless it says read_only. */
static const elk_point_t points[] = {
	{ .name = "level-setpoint", .id = { .modbus = { ELK_HOLDING, 0 } },
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .readable = true,
	  .unit = "m", .note = "level the pump holds in auto mode (registers 0 and 1)" },
	{ .name = "mode", .id = { .modbus = { ELK_HOLDING, 2 } },
	  .type = ELK_TYPE_U16 | ELK_RANGED, .range.as_u16 = { .min = 0, .max = 2, .start = 1 },
	  .readable = true, .note = "0 off, 1 auto, 2 manual" },
	{ .name = "site-name", .id = { .modbus = { ELK_HOLDING, 10 } },
	  .type = ELK_TYPE_STRING, .length = 8, .text = "NORTH-01", .readable = true, .read_only = true,
	  .note = "8 registers of two characters, read-only" },

	{ .name = "run-command", .id = { .modbus = { ELK_COIL, 0 } },
	  .type = ELK_TYPE_BOOL, .readable = true,
	  .note = "starts and stops the pump in manual mode" },

	{ .name = "high-level-alarm", .id = { .modbus = { ELK_DISCRETE, 0 } },
	  .type = ELK_TYPE_BOOL, .readable = true },
	{ .name = "low-level-alarm", .id = { .modbus = { ELK_DISCRETE, 1 } },
	  .type = ELK_TYPE_BOOL, .readable = true },
	{ .name = "pump-running", .id = { .modbus = { ELK_DISCRETE, 2 } },
	  .type = ELK_TYPE_BOOL, .readable = true },

	{ .name = "tank-level", .id = { .modbus = { ELK_INPUT, 0 } },
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .readable = true,
	  .unit = "m", .note = "registers 0 and 1" },
	{ .name = "outflow", .id = { .modbus = { ELK_INPUT, 2 } },
	  .type = ELK_TYPE_F32, .value.as_f32 = 40, .readable = true,
	  .unit = "m3/h", .note = "registers 2 and 3" },
	{ .name = "motor-current", .id = { .modbus = { ELK_INPUT, 4 } },
	  .type = ELK_TYPE_U16, .readable = true,
	  .note = "tenths of an ampere" },
	{ .name = "run-seconds", .id = { .modbus = { ELK_INPUT, 10 } },
	  .type = ELK_TYPE_U32, .readable = true,
	  .unit = "s", .note = "pump run time, registers 10 and 11" },

	/* Moves by itself, without any code of yours: from 12 to 18 and back, 0.5 degrees per second. */
	{ .name = "inlet-temperature", .id = { .modbus = { ELK_INPUT, 6 } },
	  .type = ELK_TYPE_F32, .readable = true,
	  .kind = ELK_POINT_RAMP,
	  .ramp = { .from = 12, .to = 18, .step = 0.5, .every_ms = 1000, .mode = ELK_RAMP_BOUNCE },
	  .unit = "degC", .note = "registers 6 and 7" },

	/* Seconds since 1 January 1970 (UTC). */
	{ .name = "wall-clock", .id = { .modbus = { ELK_INPUT, 20 } },
	  .type = ELK_TYPE_U32, .readable = true,
	  .kind = ELK_POINT_CLOCK, .clock_field = ELK_CLOCK_UNIX,
	  .note = "registers 20 and 21" },
};

/* Event log, read and written with function codes 0x14 and 0x15: file 1 has the records 0 and 1,
 * both starting at 0. */
static const uint16_t event_log[] = { 0, 0 };
static const elk_file_record_t files[] = {
	{ .file = 1, .record = 0, .count = 2, .values = event_log },
};

/* Alarm history, read with function code 0x18: FIFO 0, empty to start with. */
static const elk_fifo_t fifos[] = {
	{ .address = 0, .count = 0 },
};

static const elk_device_options_t devices[] = {
	{
		.name = "pump-station",
		.id = { .modbus = { .address = 1 } },
		.points = points, .point_count = sizeof points / sizeof points[0],
		.file_records = files, .file_record_count = 1,
		.fifos = fifos, .fifo_count = 1,
	},
};

int
main(void)
{
	/* The whole context in one value. It has no endpoint yet: step 2 serves it. */
	const elk_options_t options = { .devices = devices, .device_count = 1 };
	elk_t* ctx = NULL;
	elk_device_info_t info;

	if (elk_build(&ctx, &options) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	elk_device_info(elk_device_at(ctx, 0), &info);
	printf("device \"%s\", unit %u: %u holding, %u input, %u coil, %u discrete points\n",
	       info.name, (unsigned)info.unit_id, (unsigned)info.point_count[ELK_HOLDING],
	       (unsigned)info.point_count[ELK_INPUT], (unsigned)info.point_count[ELK_COIL],
	       (unsigned)info.point_count[ELK_DISCRETE]);

	elk_destroy(ctx);
	return 0;
}
```

```python
# step1.py - describe the pump station as data, build it and print what was built.
import elk

# One entry per point, like the (point ...) forms of station.scm: the name, the table and the
# first address, the type, the start value and what a person reading the register map needs.
points = [
    {"name": "level-setpoint", "modbus": ("holding", 0), "type": "f32", "value": 2.5,
     "readable": True, "writable": True,
     "unit": "m", "note": "level the pump holds in auto mode (registers 0 and 1)"},
    {"name": "mode", "modbus": ("holding", 2), "type": "u16", "value": 1, "range": (0, 2),
     "readable": True, "writable": True,
     "note": "0 off, 1 auto, 2 manual"},
    {"name": "site-name", "modbus": ("holding", 10), "type": "string", "length": 8, "text": "NORTH-01",
     "readable": True,
     "note": "8 registers of two characters, read-only"},

    {"name": "run-command", "modbus": ("coil", 0), "type": "bool",
     "readable": True, "writable": True,
     "note": "starts and stops the pump in manual mode"},

    {"name": "high-level-alarm", "modbus": ("discrete", 0), "type": "bool", "readable": True},
    {"name": "low-level-alarm", "modbus": ("discrete", 1), "type": "bool", "readable": True},
    {"name": "pump-running", "modbus": ("discrete", 2), "type": "bool", "readable": True},

    {"name": "tank-level", "modbus": ("input", 0), "type": "f32", "value": 2.5, "readable": True,
     "unit": "m", "note": "registers 0 and 1"},
    {"name": "outflow", "modbus": ("input", 2), "type": "f32", "value": 40, "readable": True,
     "unit": "m3/h", "note": "registers 2 and 3"},
    {"name": "motor-current", "modbus": ("input", 4), "type": "u16", "readable": True,
     "note": "tenths of an ampere"},
    {"name": "run-seconds", "modbus": ("input", 10), "type": "u32", "readable": True,
     "unit": "s", "note": "pump run time, registers 10 and 11"},

    # Moves by itself, without any code of yours: from 12 to 18 and back, 0.5 degrees per second.
    {"name": "inlet-temperature", "modbus": ("input", 6), "type": "f32", "readable": True,
     "ramp": {"from": 12, "to": 18, "step": 0.5, "every_ms": 1000, "mode": "bounce"},
     "unit": "degC", "note": "registers 6 and 7"},

    # Seconds since 1 January 1970 (UTC).
    {"name": "wall-clock", "modbus": ("input", 20), "type": "u32", "readable": True,
     "clock": "unix", "note": "registers 20 and 21"},
]

station = elk.BuildDevice(
    name="pump-station",
    ids=1,                      # Modbus unit id 1
    points=points,
    # Event log, read and written with function codes 0x14 and 0x15: file 1 has the records 0 and 1,
    # both starting at 0.
    file_records=[(1, 0, [0, 0])],
    # Alarm history, read with function code 0x18: FIFO 0, empty to start with.
    fifos=[(0, [])],
)

# The whole context in one value. It has no endpoint yet: step 2 serves it.
with elk.Context.build(elk.BuildDesc(devices=[station])) as ctx:
    info = ctx.devices[0].info()
    print(f"device {info.name!r}, unit {info.unit_id}, points per table: {info.point_counts}")
```

- **Scheme / Bash.** A config is a list of entries, each a keyword with values in parentheses, see the [config format](../config/format.md). Text after a `;` is a comment for the reader of the file; what a person using the station needs to know goes in [`(unit ...)` and `(note ...)`](../config/points/point.md), which the tools show. [`(type ...)`](../config/points/type.md) defaults to `u16`, a point with no behaviour is a static one, and a mapped point without the bare `readable` and `writable` flags refuses client reads and writes.
- **C.** The description is plain data, so it can be `static const`: a point is an @ref elk_point_t "elk_point_t", a device an @ref elk_device_options_t "elk_device_options_t" and the whole context an @ref elk_options_t "elk_options_t", which @ref elk_build "elk_build()" turns into a context ([building from options](../library/library-build.md)). @ref elk_destroy "elk_destroy()" releases everything the library allocated. Fields you leave out are zero, which means a static value of 0; bits need `.type = ELK_TYPE_BOOL`. As in a config, a point answers client reads only with `.readable = true`; unlike a config, a coil or holding register accepts client writes unless it says `.read_only = true`.
- **Python.** A point is a dictionary of the options of `Device.add_point()`, a device an `elk.BuildDevice` and the whole context an `elk.BuildDesc`, which `Context.build()` turns into a context; leaving its `with` block releases everything. The type of a point is a name such as `"f32"`, `"u16"`, `"bool"` or `"string"`, and a wrong name raises `ElkError` with the list of the valid ones. As in a config, a point needs `"readable": True` for client reads and `"writable": True` for client writes.

Overlapping points and addresses above 65535 are rejected.

## Check what you built

Run the whole config through the same check as before, or run the program:

```bash
./elk --check=verbose station.scm
```

```text
[tcp] 1 device on 127.0.0.1:1502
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
[config errors](../config/errors.md). The names, units and notes you wrote are what you see when the
station runs: `./elk --tui station.scm` shows every value with its unit and its note
(`unit 1 input 0 = 2.5 m  # registers 0 and 1`), and [step 6](tutorial-observe.md) shows the web UI,
where the same names, units and notes are columns. The same facts come from @ref elk_device_info "elk_device_info()"
and \ref elk::core::Device::info "Device.info()".

## Load a config in code

A program does not have to describe a device itself: @ref elk_load_config "elk_load_config()" and
\ref elk::core::Context::load_config "Context.load_config()" add the devices of a config file to a
context. The next steps do this with `station.scm`, so the programs stay short. The host side
(`set_value`, hooks, point callbacks) works on the devices it loads as on the devices it builds; step 3
shows how a program does in its own loop what the machines of a config do, and step 4 how hooks and
point callbacks react to client writes like the actions of a config.

More on the API side: [points in C](../library/library-device.md), [points in Python](../python/python-device.md).

## Next

You now have a device that clients can address, with a point for every register, coil and record of the table. It does not move yet, and nothing serves it. Next, you will serve it and read it back.

- [Step 2: Serve it and read it](tutorial-serve.md)
