# Step 1: Build the device

> **Summary:** Describe the pump station device as data, with a named point for every value and flag of the table in the tutorial start page, in a config file or in code, and check what you built. It has no protocol yet and nothing serves it.

In this step we describe the pump station as data and check what we built. The device is its points and
nothing else: no address, no protocol, nothing a client could connect to. Step 2 chooses how clients
reach it and gives the points what that protocol needs. At the end of this step you have the station of the
[start page](tutorial-start.md#the-station) as a file `station.scm`, and as a program that builds it in
code. The later steps load `station.scm`, so save it even if you follow the C or Python route.

## Start with one point

Let's begin with the smallest station that elk accepts: one device and one point, the level setpoint. In
the config route we save this as `station.scm`; in C and Python the same description is data that we hand
to elk, and the program prints what elk built.

```scheme
(device "pump-station"
  (point "level-setpoint" (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode")))
```

```c
/* step1.c */
#include <stdio.h>
#include "elk.h"

/* The id of a point that no protocol knows about. (A zeroed id would place it in a table.) */
#define UNMAPPED .id = { .modbus = { ELK_SPACE_NONE } }

static const elk_point_t points[] = {
	{ .name = "level-setpoint", UNMAPPED,
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .unit = "m",
	  .note = "level the pump holds in auto mode" },
};

static const elk_device_options_t devices[] = {
	{
		.name = "pump-station",
		/* No unit id: the device has no protocol at all. */
		.id = { .modbus = { .address = ELK_NO_UNIT_ID } },
		.points = points, .point_count = sizeof points / sizeof points[0],
	},
};

int
main(void)
{
	/* The whole context in one value. It has no endpoint yet: step 2 serves it. */
	const elk_options_t options = { .devices = devices, .device_count = 1 };
	elk_t* ctx = NULL;
	elk_device_info_t info;
	elk_point_t point;
	uint32_t point_count = 0;

	if (elk_build(&ctx, &options) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	elk_device_info(elk_device_at(ctx, 0), &info);
	while (elk_device_point_at(elk_device_at(ctx, 0), point_count, &point))
	{
		point_count++;
	}
	printf("device \"%s\", points: %u\n", info.name, (unsigned)point_count);

	elk_destroy(ctx);
	return 0;
}
```

```python
# step1.py
import elk

points = [
    {"name": "level-setpoint", "type": "f32", "value": 2.5, "unit": "m",
     "note": "level the pump holds in auto mode"},
]

station = elk.BuildDevice(name="pump-station", ids=None, points=points)  # ids=None: no protocol at all

with elk.Context.build(elk.BuildDesc(devices=[station])) as ctx:
    print(f"device 'pump-station', points: {len(ctx.devices[0].points())}")
```

Now we check what we built. The config route asks `elk` to read the file; nothing is opened. The C and
Python programs run and print one line.

```bash
./elk --check=verbose station.scm
```

```text
1 device, no endpoint: the config only simulates the devices
config OK
```

```text
device "pump-station", points: 1
device 'pump-station', points: 1
```

The first block is the config's check, the second the line of the C program and then of the Python script.

A point has a name, a type, a start value (`static 2.5`), a unit and a note. The unit and the note travel
with the point: the terminal UI and the web UI show them, a comment in the file is lost. The device has no
`(id ...)`, and that is the whole point of this step: nothing here depends on a protocol.

## Add the mode, the site name and the run command

The mode comes next. A range keeps it between 0 and 2, whatever tries to set it. The site name is text:
`(length 8)` leaves room for 16 characters. The run command is an on/off flag, a point of `(type bool)`.
We add these entries to the device, after the setpoint:

```scheme
  (point "mode" (static 1) (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual"))
  (point "site-name" (type string) (length 8) (static "NORTH-01") (note "site name"))
  (point "run-command" (type bool) (note "starts and stops the pump in manual mode"))
```

```c
	{ .name = "mode", UNMAPPED,
	  .type = ELK_TYPE_U16 | ELK_RANGED, .range.as_u16 = { .min = 0, .max = 2, .start = 1 },
	  .note = "0 off, 1 auto, 2 manual" },
	{ .name = "site-name", UNMAPPED,
	  .type = ELK_TYPE_STRING, .length = 8, .text = "NORTH-01", .note = "site name" },
	{ .name = "run-command", UNMAPPED,
	  .type = ELK_TYPE_BOOL, .note = "starts and stops the pump in manual mode" },
```

```python
    {"name": "mode", "type": "u16", "value": 1, "range": (0, 2), "note": "0 off, 1 auto, 2 manual"},
    {"name": "site-name", "type": "string", "length": 8, "text": "NORTH-01", "note": "site name"},
    {"name": "run-command", "type": "bool", "note": "starts and stops the pump in manual mode"},
```

Run the check again. The config still says `config OK` and the programs count what we added: four points.

```text
device "pump-station", points: 4
device 'pump-station', points: 4
```

## Add the measurements and the alarms

The rest are three alarm flags and four measurements. The shape is the same:

```scheme
  (point "high-level-alarm" (type bool))
  (point "low-level-alarm" (type bool))
  (point "pump-running" (type bool))
  (point "tank-level" (type float32) (static 2.5) (unit "m"))
  (point "outflow" (type float32) (static 40) (unit "m3/h"))
  (point "motor-current" (static 0) (note "tenths of an ampere"))
  (point "run-seconds" (type u32) (static 0) (unit "s") (note "pump run time"))
```

```c
	{ .name = "high-level-alarm", UNMAPPED, .type = ELK_TYPE_BOOL },
	{ .name = "low-level-alarm", UNMAPPED, .type = ELK_TYPE_BOOL },
	{ .name = "pump-running", UNMAPPED, .type = ELK_TYPE_BOOL },
	{ .name = "tank-level", UNMAPPED, .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .unit = "m" },
	{ .name = "outflow", UNMAPPED, .type = ELK_TYPE_F32, .value.as_f32 = 40, .unit = "m3/h" },
	{ .name = "motor-current", UNMAPPED, .type = ELK_TYPE_U16, .note = "tenths of an ampere" },
	{ .name = "run-seconds", UNMAPPED, .type = ELK_TYPE_U32, .unit = "s", .note = "pump run time" },
```

```python
    {"name": "high-level-alarm", "type": "bool"},
    {"name": "low-level-alarm", "type": "bool"},
    {"name": "pump-running", "type": "bool"},
    {"name": "tank-level", "type": "f32", "value": 2.5, "unit": "m"},
    {"name": "outflow", "type": "f32", "value": 40, "unit": "m3/h"},
    {"name": "motor-current", "type": "u16", "value": 0, "note": "tenths of an ampere"},
    {"name": "run-seconds", "type": "u32", "value": 0, "unit": "s", "note": "pump run time"},
```

```text
device "pump-station", points: 11
device 'pump-station', points: 11
```

## Add what moves by itself

Two more points need no code to be alive:

```scheme
  (point "inlet-temperature" (type float32) (ramp (from 12) (to 18) (step 0.5) (every-ms 1000) (mode bounce))
    (unit "degC"))
  (point "wall-clock" (type u32) (clock unix))
```

```c
	{ .name = "inlet-temperature", UNMAPPED,
	  .type = ELK_TYPE_F32, .kind = ELK_POINT_RAMP,
	  .ramp = { .from = 12, .to = 18, .step = 0.5, .every_ms = 1000, .mode = ELK_RAMP_BOUNCE },
	  .unit = "degC" },
	{ .name = "wall-clock", UNMAPPED,
	  .type = ELK_TYPE_U32, .kind = ELK_POINT_CLOCK, .clock_field = ELK_CLOCK_UNIX },
```

```python
    {"name": "inlet-temperature", "type": "f32",
     "ramp": {"from": 12, "to": 18, "step": 0.5, "every_ms": 1000, "mode": "bounce"},
     "unit": "degC"},
    {"name": "wall-clock", "type": "u32", "clock": "unix"},
```

The inlet temperature is a *ramp*: it climbs in steps of 0.5 every second, then comes back, and the value
is computed when something reads it, so nothing of yours has to run ([`ramp`](../config/behaviours/ramp.md)).
The wall clock is a *clock* point ([`clock`](../config/behaviours/clock.md)).

## The whole station

Here is everything together, as one file per route. The config is the `station.scm` that step 2 extends,
so save it even if you follow the C or Python route. The C and Python programs hold the same description as
data, entry for entry, build it and print what was built.

```scheme
; station.scm - the pump station: one device and its points, no protocol yet.
; Step 2 gives the points their places for the protocol you choose.

(device "pump-station"
  (note "A tank, one pump and their alarms, as the operators of the site see them")

  ; Settings and commands.
  (point "level-setpoint" (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode"))
  (point "mode" (static 1) (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual"))
  (point "site-name" (type string) (length 8) (static "NORTH-01") (note "site name"))
  (point "run-command" (type bool) (note "starts and stops the pump in manual mode"))

  ; Alarms and status.
  (point "high-level-alarm" (type bool))
  (point "low-level-alarm" (type bool))
  (point "pump-running" (type bool))

  ; Measurements.
  (point "tank-level" (type float32) (static 2.5) (unit "m"))
  (point "outflow" (type float32) (static 40) (unit "m3/h"))
  (point "motor-current" (static 0) (note "tenths of an ampere"))
  (point "run-seconds" (type u32) (static 0) (unit "s") (note "pump run time"))

  ; Move by themselves, without any code of yours: from 12 to 18 and back, 0.5 degrees per second;
  ; seconds since 1 January 1970.
  (point "inlet-temperature" (type float32) (ramp (from 12) (to 18) (step 0.5) (every-ms 1000) (mode bounce))
    (unit "degC"))
  (point "wall-clock" (type u32) (clock unix)))
```

```c
/* step1.c - describe the pump station as data, build it and print what was built. */
#include <stdio.h>
#include "elk.h"

/* The id of a point that no protocol knows about. (A zeroed id would place it in a table.) */
#define UNMAPPED .id = { .modbus = { ELK_SPACE_NONE } }

/* One entry per point, like the (point ...) forms of station.scm: the name, the type, the start
 * value and what a person using the station needs. */
static const elk_point_t points[] = {
	{ .name = "level-setpoint", UNMAPPED,
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .unit = "m",
	  .note = "level the pump holds in auto mode" },
	{ .name = "mode", UNMAPPED,
	  .type = ELK_TYPE_U16 | ELK_RANGED, .range.as_u16 = { .min = 0, .max = 2, .start = 1 },
	  .note = "0 off, 1 auto, 2 manual" },
	{ .name = "site-name", UNMAPPED,
	  .type = ELK_TYPE_STRING, .length = 8, .text = "NORTH-01", .note = "site name" },
	{ .name = "run-command", UNMAPPED,
	  .type = ELK_TYPE_BOOL, .note = "starts and stops the pump in manual mode" },
	{ .name = "high-level-alarm", UNMAPPED, .type = ELK_TYPE_BOOL },
	{ .name = "low-level-alarm", UNMAPPED, .type = ELK_TYPE_BOOL },
	{ .name = "pump-running", UNMAPPED, .type = ELK_TYPE_BOOL },
	{ .name = "tank-level", UNMAPPED, .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .unit = "m" },
	{ .name = "outflow", UNMAPPED, .type = ELK_TYPE_F32, .value.as_f32 = 40, .unit = "m3/h" },
	{ .name = "motor-current", UNMAPPED, .type = ELK_TYPE_U16, .note = "tenths of an ampere" },
	{ .name = "run-seconds", UNMAPPED, .type = ELK_TYPE_U32, .unit = "s", .note = "pump run time" },
	{ .name = "inlet-temperature", UNMAPPED,
	  .type = ELK_TYPE_F32, .kind = ELK_POINT_RAMP,
	  .ramp = { .from = 12, .to = 18, .step = 0.5, .every_ms = 1000, .mode = ELK_RAMP_BOUNCE },
	  .unit = "degC" },
	{ .name = "wall-clock", UNMAPPED,
	  .type = ELK_TYPE_U32, .kind = ELK_POINT_CLOCK, .clock_field = ELK_CLOCK_UNIX },
};

static const elk_device_options_t devices[] = {
	{
		.name = "pump-station",
		/* No unit id: the device has no protocol at all. */
		.id = { .modbus = { .address = ELK_NO_UNIT_ID } },
		.points = points, .point_count = sizeof points / sizeof points[0],
	},
};

int
main(void)
{
	/* The whole context in one value. It has no endpoint yet: step 2 serves it. */
	const elk_options_t options = { .devices = devices, .device_count = 1 };
	elk_t* ctx = NULL;
	elk_device_info_t info;
	elk_point_t point;
	uint32_t point_count = 0;

	if (elk_build(&ctx, &options) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	elk_device_info(elk_device_at(ctx, 0), &info);
	while (elk_device_point_at(elk_device_at(ctx, 0), point_count, &point))
	{
		point_count++;
	}
	printf("device \"%s\", points: %u\n", info.name, (unsigned)point_count);

	elk_destroy(ctx);
	return 0;
}
```

```python
# step1.py - describe the pump station as data, build it and print what was built.
import elk

# One entry per point, like the (point ...) forms of station.scm: the name, the type, the start
# value and what a person using the station needs.
points = [
    {"name": "level-setpoint", "type": "f32", "value": 2.5, "unit": "m",
     "note": "level the pump holds in auto mode"},
    {"name": "mode", "type": "u16", "value": 1, "range": (0, 2), "note": "0 off, 1 auto, 2 manual"},
    {"name": "site-name", "type": "string", "length": 8, "text": "NORTH-01", "note": "site name"},
    {"name": "run-command", "type": "bool", "note": "starts and stops the pump in manual mode"},
    {"name": "high-level-alarm", "type": "bool"},
    {"name": "low-level-alarm", "type": "bool"},
    {"name": "pump-running", "type": "bool"},
    {"name": "tank-level", "type": "f32", "value": 2.5, "unit": "m"},
    {"name": "outflow", "type": "f32", "value": 40, "unit": "m3/h"},
    {"name": "motor-current", "type": "u16", "value": 0, "note": "tenths of an ampere"},
    {"name": "run-seconds", "type": "u32", "value": 0, "unit": "s", "note": "pump run time"},
    {"name": "inlet-temperature", "type": "f32",
     "ramp": {"from": 12, "to": 18, "step": 0.5, "every_ms": 1000, "mode": "bounce"},
     "unit": "degC"},
    {"name": "wall-clock", "type": "u32", "clock": "unix"},
]

station = elk.BuildDevice(name="pump-station", ids=None, points=points)  # ids=None: no protocol at all

with elk.Context.build(elk.BuildDesc(devices=[station])) as ctx:
    print(f"device 'pump-station', points: {len(ctx.devices[0].points())}")
```

- **Scheme / Bash.** A config is a list of entries, each a keyword with values in parentheses, see the [config format](../config/format.md). Text after a `;` is a comment for the reader of the file; what a person using the station needs to know goes in [`(unit ...)` and `(note ...)`](../config/points/point.md), which the tools show. [`(type ...)`](../config/points/type.md) defaults to `u16`, and a point with no behaviour is a static one.
- **C.** The description is plain data, so it can be `static const`: a point is an @ref elk_point_t "elk_point_t", a device an @ref elk_device_options_t "elk_device_options_t" and the whole context an @ref elk_options_t "elk_options_t", which @ref elk_build "elk_build()" turns into a context ([building from options](../library/library-build.md)). @ref elk_destroy "elk_destroy()" releases everything the library allocated. Fields you leave out are zero, which means a static value of 0, and an id of zero would place the point in a protocol's tables: the `UNMAPPED` id and `ELK_NO_UNIT_ID` say there is none. Flags need `.type = ELK_TYPE_BOOL`.
- **Python.** A point is a dictionary of the options of `Device.add_point()`, a device an `elk.BuildDevice` and the whole context an `elk.BuildDesc`, which `Context.build()` turns into a context; leaving its `with` block releases everything. `ids=None` and a point without a `modbus` entry say there is no protocol. The type of a point is a name such as `"f32"`, `"u16"`, `"bool"` or `"string"`, and a wrong name raises `ElkError` with the list of the valid ones.

## Check what you built

Run the whole config through the same check as before, or run the program:

```bash
./elk --check=verbose station.scm
```

```text
1 device, no endpoint: the config only simulates the devices
config OK
```

The C program prints this line:

```text
device "pump-station", points: 13
```

and the Python script this one:

```text
device 'pump-station', points: 13
```

Plain `--check` prints nothing when the file is valid; a mistake is reported with its file and line, see
[config errors](../config/errors.md). To see the station live, run `./elk --tui station.scm`: it shows every value with its unit and its note, and the
inlet temperature and the wall clock move. The place of a point is `unit - none` for now:

```text
unit - none level-setpoint = 2.5 m  # level the pump holds in auto mode
unit - none mode = 1  # 0 off, 1 auto, 2 manual
```

Step 2 gives each point its place. [Step 6](tutorial-observe.md) shows the web UI, where the same names, units and notes are
columns. The same facts come from @ref elk_device_info "elk_device_info()" and
\ref elk::core::Device::info "Device.info()".

## Load a config in code

A program does not have to describe a device itself: @ref elk_load_config "elk_load_config()" and
\ref elk::core::Context::load_config "Context.load_config()" add the devices of a config file to a
context. The next steps do this with `station.scm`, so the programs stay short. The host side
(`set_value`, hooks, point callbacks) works on the devices it loads as on the devices it builds; step 3
shows how a program does in its own loop what the machines of a config do, and step 4 how hooks and
point callbacks react to client writes like the actions of a config.

More on the API side: [points in C](../library/library-device.md), [points in Python](../python/python-device.md).

## Next

You now have a device with a point for every value and flag of the table. It does not move yet, it has no protocol and nothing serves it. In the next step you choose how clients reach it and serve it.

- [Step 2: Choose a protocol and serve it](tutorial-serve.md)
