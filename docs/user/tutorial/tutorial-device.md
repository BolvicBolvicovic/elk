# Step 1: Build the device

> **Summary:** Describe the pump station device as data, with its unit id and a named point for every register, coil and record of the table in the tutorial start page, in a config file or in code, and check what you built.

A client sees a device only through four tables of up to 65536 addresses each (coils, discrete inputs,
input registers, holding registers) plus, for the function codes that are not tables, file records and
FIFO queues. Only the points you describe exist: every other address is undefined, and a client that
touches it gets Modbus exception 02 (illegal data address). A device is reached through its unit id, the
address a client puts in its requests.

At the end of this step you have the whole station of the [start page](tutorial-start.md#the-station),
as a file `station.scm` and as a program that builds it in code. The later steps load `station.scm`, so
save it even if you follow the C or Python route.

All three routes describe the station rather than assemble it: you write down what exists, and elk builds
it. That is why every point has a *name* that says what it is, such as `tank-level`, and a *note* and a
*unit* for the details a person needs, instead of a name made of its address and a comment next to it.
The name, the unit and the note travel with the point: the terminal UI, the web UI and the host API show
them, a comment is lost.

## Describe the points

Each entry below is one point: its name, the table, the first address, the type and the value the point
starts with. A float32 or u32 takes two registers (the high word comes first, the usual layout), so the setpoint
occupies holding 0 and 1 and the mode sits at holding 2. The site name is a string of 8 registers, two
characters each, and read-only: a client that writes it gets exception 02.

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
