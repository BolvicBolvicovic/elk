# Step 3: Make it behave

> **Summary:** Make the station move like a plant: the tank fills, the pump runs in auto or manual mode, the alarms follow the level and the motor current follows the pump, described in the config or computed by your own program.

So far every value is fixed. This step models the *process* behind the tables (water in, water out, a motor
drawing current):

- **Scheme / Bash**: the config file holds the behaviours of the points (sine, lag, noise, clock) and two *machines*, small state machines that own some points.
- **C**: the program describes the same behaviours as points ([`elk_point_t`](../library/library-device.md#behaviours)) of an `elk_build()` description, and what the machines do is plain C in its server loop: it reads what clients wrote and publishes the measurements with `set_value`.
- **Python**: the same, with `sine`, `lag` and `noise` in the point dictionaries of a `Context.build()` description and a loop of the script.

All routes model the same plant:

- The tank gains 2 cm per second while the pump is stopped and loses 4 cm per second while it runs.
- Mode 0 (off): the pump is stopped. Mode 1 (auto): it starts when the level is more than 0.3 m above the setpoint and stops when the level is more than 0.3 m below it. Mode 2 (manual): it follows the run command coil.
- The high-level alarm is on above 4 m, the low-level alarm below 1 m.
- The motor current is 12 A while the pump runs.

## The model

Let's build `pump-station.scm` in three parts, in one file. It is the device of steps 1 and 2 with live values and two *machines*. The C and Python programs further down describe the same device in code and run the same process themselves.

First the points. Most are those of step 2. Three are new: the outflow wanders by itself, the motor current follows the "pump running" bit, and the wall clock shows the time. The tank level and the run time are plain points for now, and the machines of the next parts write them:

```scheme
; pump-station.scm - the pump station of steps 1 and 2 with live values and a process behind them.
; Machines address values by table and address, so the comments below say which point is meant.

(endpoint "tcp" (transport tcp) (port 1502) (seed 7))

(device "pump-station"
  (id (modbus 1))
  (note "A tank, one pump and their alarms, as the SCADA of the site sees them")

  ; Holding registers, coil and discrete inputs: as in step 2.
  (point "level-setpoint" (id (modbus (holding 0))) readable writable (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode (registers 0 and 1)"))
  (point "mode" (id (modbus (holding 2))) readable writable (type u16) (static 1)
    (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual"))
  (point "site-name" (id (modbus (holding 10))) readable (type string) (length 8) (static "NORTH-01")
    (note "8 registers of two characters, read-only"))
  (point "run-command" (id (modbus (coil 0))) readable writable
    (note "starts and stops the pump in manual mode"))
  (point "high-level-alarm" (id (modbus (discrete 0))) readable
    (note "set by the alarms machine"))
  (point "low-level-alarm" (id (modbus (discrete 1))) readable
    (note "set by the alarms machine"))
  (point "pump-running" (id (modbus (discrete 2))) readable
    (note "set by the pump machine"))

  ; Tank level and pump run time: the pump machine below writes them.
  (point "tank-level" (id (modbus (input 0))) readable (type float32) (static 2.5)
    (unit "m") (note "written by the pump machine"))
  (point "run-seconds" (id (modbus (input 10))) readable (type u32) (static 0)
    (unit "s") (note "written by the pump machine"))

  ; 40 plus or minus 6 over a two-minute period, with some random noise.
  (point "outflow" (id (modbus (input 2))) readable (type float32)
    (sine (offset 40) (amplitude 6) (period-ms 120000))
    (noise (amplitude 0.8) (every-ms 500) (distribution gaussian))
    (unit "m3/h"))

  ; Heads for 12.0 A (120) while "pump-running" is on and back to 0 when it is off, closing 63%
  ; of the gap every 1.5 seconds.
  (point "motor-current" (id (modbus (input 4))) readable (type u16)
    (lag (target (discrete 2)) (tau-ms 1500) (gain 120))
    (noise (amplitude 2) (every-ms 250))
    (note "tenths of an ampere"))

  (point "wall-clock" (id (modbus (input 20))) readable (type u32) (clock unix)
    (note "registers 20 and 21"))

  ; ... the machines go here
```

Two things to notice. `(lag (target (discrete 2)) ...)` follows another point, so the current rises and falls with `pump-running` without a line of logic. And `(noise ...)` is added on top of a behaviour, not instead of it.

Next the pump. A *machine* is a small state machine that owns some points: it writes them on every step, and client writes to them are refused. This one has two states and two transitions. Append it inside the `(device ...)` form, after the points:

```scheme
  ; The pump. The tank gains 2 cm per second while the pump is stopped and loses 4 cm per
  ; second while it runs. (elapsed-ms) is the time since the machine last ran.
  (machine pump
    (initial stopped)
    (var seconds 0)

    (state stopped
      (on-enter (set! (discrete 2) #f))                 ; pump-running
      (on-tick (set! (input 0)                          ; tank-level
                     (min 5 (+ (input 0) (/ (* 0.02 (elapsed-ms)) 1000))))))
    (state running
      (on-enter (set! (discrete 2) #t))
      (on-tick (set! (input 0) (max 0 (- (input 0) (/ (* 0.04 (elapsed-ms)) 1000))))
               (set! seconds (+ seconds (/ (elapsed-ms) 1000)))
               (set! (input 10) seconds)))              ; run-seconds

    ; Start: auto mode (mode 1) and the level above setpoint + 0.3 m, or manual mode (mode 2)
    ; and the run command on. Here (holding 2) is mode, (holding 0) level-setpoint, (input 0)
    ; tank-level and (coil 0) run-command.
    (transition stopped running
      (when (or (and (= (holding 2) 1) (> (input 0) (+ (holding 0) 0.3)))
                (and (= (holding 2) 2) (coil 0)))))
    ; Stop: mode off, or auto mode and the level below setpoint - 0.3 m, or manual mode and
    ; the run command off.
    (transition running stopped
      (when (or (= (holding 2) 0)
                (and (= (holding 2) 1) (< (input 0) (- (holding 0) 0.3)))
                (and (= (holding 2) 2) (not (coil 0)))))))
```

`on-tick` runs on every step while the machine is in that state, and `(elapsed-ms)` is the time since the machine last ran, so the tank gains and loses level at the same rate whatever the step length. A `transition` fires when its `when` expression is true. Addresses such as `(holding 2)` are the mode, the setpoint and the run command that clients write.

Last the alarms, a second machine with one state, and the parentheses that close the device:

```scheme
  ; The alarms: high above 4 m, low below 1 m.
  (machine alarms
    (initial watching)
    (state watching
      (on-tick (set! (discrete 0) (> (input 0) 4))      ; high-level-alarm, tank-level
               (set! (discrete 1) (< (input 0) 1))))))  ; low-level-alarm
```

```c
/* simulate.c - describe the pump station with live values, serve it and play the process. */
#include <stdbool.h>
#include <stdio.h>
#include "elk.h"

/* As in step 2: the points a client writes, the ones the program drives, and three that move by
 * themselves (outflow, motor current and the wall clock). */
static const elk_point_t points[] = {
	{ .name = "level-setpoint", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0) },
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .readable = true,
	  .unit = "m", .note = "level the pump holds in auto mode (registers 0 and 1)" },
	{ .name = "mode", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 2) },
	  .type = ELK_TYPE_U16 | ELK_RANGED, .range.as_u16 = { .min = 0, .max = 2, .start = 1 },
	  .readable = true, .note = "0 off, 1 auto, 2 manual" },
	{ .name = "site-name", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10) },
	  .type = ELK_TYPE_STRING, .length = 8, .text = "NORTH-01", .readable = true, .read_only = true,
	  .note = "8 registers of two characters, read-only" },
	{ .name = "run-command", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0) },
	  .type = ELK_TYPE_BOOL, .readable = true,
	  .note = "starts and stops the pump in manual mode" },
	{ .name = "high-level-alarm", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, 0) },
	  .type = ELK_TYPE_BOOL, .readable = true, .note = "set by the program" },
	{ .name = "low-level-alarm", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, 1) },
	  .type = ELK_TYPE_BOOL, .readable = true, .note = "set by the program" },
	{ .name = "pump-running", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, 2) },
	  .type = ELK_TYPE_BOOL, .readable = true, .note = "set by the program" },
	{ .name = "tank-level", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 0) },
	  .type = ELK_TYPE_F32, .value.as_f32 = 2.5, .readable = true,
	  .unit = "m", .note = "set by the program" },
	{ .name = "run-seconds", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 10) },
	  .type = ELK_TYPE_U32, .readable = true,
	  .unit = "s", .note = "set by the program" },

	/* 40 plus or minus 6 over a two-minute period, with some gaussian noise. */
	{ .name = "outflow", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 2) },
	  .type = ELK_TYPE_F32, .readable = true,
	  .kind = ELK_POINT_SINE, .sine = { .offset = 40, .amplitude = 6, .period_ms = 120000 },
	  .noise = { .amplitude = 0.8, .every_ms = 500, .gaussian = true },
	  .unit = "m3/h" },

	/* Heads for 12.0 A (120) while "pump-running" (discrete 2) is on and back to 0 when it is
	 * off, closing 63% of the gap every 1.5 seconds. */
	{ .name = "motor-current", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 4) },
	  .type = ELK_TYPE_U16, .readable = true,
	  .kind = ELK_POINT_LAG,
	  .lag = { .target_point = "pump-running", .tau_ms = 1500, .gain = 120 },
	  .noise = { .amplitude = 2, .every_ms = 250 },
	  .note = "tenths of an ampere" },

	{ .name = "wall-clock", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 20) },
	  .type = ELK_TYPE_U32, .readable = true,
	  .kind = ELK_POINT_CLOCK, .clock_field = ELK_CLOCK_UNIX,
	  .note = "registers 20 and 21" },
};

static const char* const endpoint_ids[] = { "tcp" };

static const elk_device_options_t devices[] = {
	{
		.name = "pump-station",
		.ids = { ELK_MODBUS_UNIT(1) },
		.points = points, .point_count = sizeof points / sizeof points[0],
		.endpoints = endpoint_ids, .endpoint_count = 1,
	},
};

int
main(void)
{
	/* Modbus TCP on 127.0.0.1:1502, as in the config; seed 7 makes the random parts repeat on
	 * every run. */
	elk_endpoint_options_t endpoint = { 0 };

	endpoint.id = "tcp";
	endpoint.seed = 7;

	const elk_options_t options = {
		.devices = devices, .device_count = 1,
		.endpoints = &endpoint, .endpoint_count = 1,
	};
	elk_t* ctx = NULL;

	if (elk_build(&options, &ctx) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	const char* dev = "pump-station";
	const char* server = "tcp";	/* the id of the (endpoint ...) form */

	/* The state of the process, kept by the program: what the machines of the config keep. */
	double level = 2.5;      /* tank level in metres */
	bool pump = false;       /* the pump machine: true in its "running" state */
	double run_seconds = 0;  /* its variable `seconds` */
	uint64_t last_ms = elk_now_ms();

	while (elk_step(ctx, 100) == ELK_OK)
	{
		/* Seconds since the previous pass of this loop: the (elapsed-ms) of the machines. */
		uint64_t now_ms = elk_now_ms();
		double seconds = (double)(now_ms - last_ms) / 1000.0;

		last_ms = now_ms;

		/* What a client may have written: the setpoint (holding 0), the mode (holding 2)
		 * and the run command (coil 0). The calls below can only fail when no point starts
		 * at the address, and the points are there, so the results are not checked. */
		elk_value_t setpoint = { 0 };	/* a float32: value.as_f32 */
		elk_value_t mode = { 0 };	/* a u16: value.as_u16 */
		elk_value_t run_command = { 0 };	/* a coil: value.as_bool */

		elk_device_read(ctx, device, "level-setpoint", &setpoint);
		elk_device_read(ctx, device, "mode", &mode);
		elk_device_read(ctx, device, "run-command", &run_command);

		/* The on-tick of each state: the tank gains 2 cm per second while the pump is stopped
		 * and loses 4 cm per second while it runs. */
		if (pump)
		{
			level -= 0.04 * seconds;
			run_seconds += seconds;
		}
		else
			level += 0.02 * seconds;
		if (level < 0)
			level = 0;
		if (level > 5)
			level = 5;

		/* The transitions. Start: auto mode (1) and the level above setpoint + 0.3 m, or
		 * manual mode (2) and the run command on. Stop: mode off (0), or auto mode and the
		 * level below setpoint - 0.3 m, or manual mode and the run command off. */
		if (!pump &&
		    ((mode.value.as_u16 == 1 && level > setpoint.value.as_f32 + 0.3) ||
		     (mode.value.as_u16 == 2 && run_command.value.as_bool)))
			pump = true;
		else if (pump &&
			 (mode.value.as_u16 == 0 || (mode.value.as_u16 == 1 && level < setpoint.value.as_f32 - 0.3) ||
			  (mode.value.as_u16 == 2 && !run_command.value.as_bool)))
			pump = false;

		/* Publish what the machines set. Clients can read these points but not write them. */
		elk_device_write(ctx, device, "tank-level", &ELK_F32(level), ELK_WRITE_HOST_OWNED);          /* tank-level */
		elk_device_write(ctx, device, "run-seconds", &ELK_U32(run_seconds), ELK_WRITE_HOST_OWNED);   /* run-seconds */
		elk_device_write(ctx, device, "pump-running", &ELK_BOOL(pump), ELK_WRITE_HOST_OWNED);        /* pump-running */
		elk_device_write(ctx, device, "high-level-alarm", &ELK_BOOL(level > 4), ELK_WRITE_HOST_OWNED);   /* high-level-alarm */
		elk_device_write(ctx, device, "low-level-alarm", &ELK_BOOL(level < 1), ELK_WRITE_HOST_OWNED);   /* low-level-alarm */
	}

	elk_destroy(ctx);
	return 0;
}
```

```python
# simulate.py - describe the pump station with live values, serve it and play the process.
import time
import elk

# As in step 2: the points a client writes, the ones the script drives, and three that move by
# themselves (outflow, motor current and the wall clock).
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
    {"name": "high-level-alarm", "modbus": ("discrete", 0), "type": "bool",
     "readable": True, "note": "set by the script"},
    {"name": "low-level-alarm", "modbus": ("discrete", 1), "type": "bool",
     "readable": True, "note": "set by the script"},
    {"name": "pump-running", "modbus": ("discrete", 2), "type": "bool",
     "readable": True, "note": "set by the script"},
    {"name": "tank-level", "modbus": ("input", 0), "type": "f32", "value": 2.5,
     "readable": True, "unit": "m", "note": "set by the script"},
    {"name": "run-seconds", "modbus": ("input", 10), "type": "u32",
     "readable": True, "unit": "s", "note": "set by the script"},

    # 40 plus or minus 6 over a two-minute period, with some gaussian noise.
    {"name": "outflow", "modbus": ("input", 2), "type": "f32", "readable": True,
     "sine": elk.Sine(40, 6, 120000),
     "noise": elk.Noise(0.8, every_ms=500, distribution="gaussian"),
     "unit": "m3/h"},

    # Heads for 12.0 A (120) while "pump-running" (discrete 2) is on and back to 0 when it is off,
    # closing 63% of the gap every 1.5 seconds.
    {"name": "motor-current", "modbus": ("input", 4), "type": "u16", "readable": True,
     "lag": elk.Lag("pump-running", 1500, gain=120),
     "noise": elk.Noise(2, every_ms=250),
     "note": "tenths of an ampere"},

    {"name": "wall-clock", "modbus": ("input", 20), "type": "u32", "readable": True,
     "clock": "unix", "note": "registers 20 and 21"},
]

station = elk.BuildDevice(name="pump-station", ids=1, points=points, endpoints=["tcp"])

# Modbus TCP on 127.0.0.1:1502, as in the config; seed 7 makes the random parts repeat on every run.
description = elk.BuildDesc(
    devices=[station],
    endpoints=[elk.EndpointOptions(id="tcp", port=1502, seed=7)],
)

with elk.Context.build(description) as ctx:
    dev = ctx.devices[0]

    # The state of the process, kept by the script: what the machines of the config keep.
    level = 2.5               # tank level in metres
    pump = False              # the pump machine: True in its "running" state
    run_seconds = 0.0         # its variable `seconds`
    last = time.monotonic()
    shown = last

    try:
        with ctx.endpoints[0].start():  # serves on a background thread
            while True:
                time.sleep(0.1)
                now = time.monotonic()
                seconds = now - last   # the (elapsed-ms) of the machines, in seconds
                last = now

                # What a client may have written: the setpoint (holding 0), the mode (holding 2)
                # and the run command (coil 0).
                setpoint = dev.get_value("level-setpoint")
                mode = dev.get_value("mode")
                run_command = dev.get_value("run-command")

                # The on-tick of each state: the tank gains 2 cm per second while the pump is
                # stopped and loses 4 cm per second while it runs.
                if pump:
                    level -= 0.04 * seconds
                    run_seconds += seconds
                else:
                    level += 0.02 * seconds
                level = min(max(level, 0.0), 5.0)

                # The transitions. Start: auto mode (1) and the level above setpoint + 0.3 m, or
                # manual mode (2) and the run command on. Stop: mode off (0), or auto mode and the
                # level below setpoint - 0.3 m, or manual mode and the run command off.
                if not pump and ((mode == 1 and level > setpoint + 0.3) or (mode == 2 and run_command)):
                    pump = True
                elif pump and (mode == 0 or (mode == 1 and level < setpoint - 0.3)
                               or (mode == 2 and not run_command)):
                    pump = False

                # Publish what the machines set. Clients can read these points but not write them.
                dev.set_value("tank-level", level)           # tank-level
                dev.set_value("run-seconds", run_seconds)    # run-seconds
                dev.set_value("pump-running", pump)         # pump-running
                dev.set_value("high-level-alarm", level > 4)    # high-level-alarm
                dev.set_value("low-level-alarm", level < 1)    # low-level-alarm

                if now - shown >= 1:   # show the tank once a second
                    shown = now
                    print(f"level {level:.2f} m, pump {'running' if pump else 'stopped'}")
    except KeyboardInterrupt:
        pass                  # Ctrl-C ends the script; the with blocks have closed everything
```

- **Scheme / Bash.** `sine` and `noise` make the outflow wander around 40 m3/h, and `lag` makes the motor current follow the "pump running" bit like a real motor ([`sine`](../config/behaviours/sine.md), [`noise`](../config/behaviours/noise.md), [`lag`](../config/behaviours/lag.md), [`clock`](../config/behaviours/clock.md)). `(seed 7)` makes the random parts repeat on every run ([`seed`](../config/endpoint/seed.md)). The points keep the names of step 1, but a machine addresses a value by its table and address, so a comment next to each address says which point it is. The `pump` machine is the control logic: its `transition` lines read the mode, the setpoint and the coil that a client can write, and `elapsed-ms` is the time since the machine last ran, so the result does not depend on how often a client polls. See [machines](../config/machines/index.md) and [expressions](../config/machines/expressions.md).
- **C.** The points are the same data as in steps 1 and 2, and the behaviours are fields of the point: `.kind = ELK_POINT_SINE` with `.sine`, `.kind = ELK_POINT_LAG` with `.lag` (here following the discrete input 2, the "pump running" bit), and `.noise`, which also works on a static, ramp or lag point. A lag with no `gain` set has gain 1; here `.gain = 120` turns the bit into tenths of an ampere. `endpoint.seed` is the `(seed 7)` of the config, and the endpoint comes out of the same description, so `elk_endpoint_at(ctx, 0)` hands it over once @ref elk_build "elk_build()" has made the context. The machines become the loop around @ref elk_step "elk_step()": the program keeps their state in its own variables, reads what a client may have written with @ref elk_device_read "elk_device_read()", and publishes what the machines would set with @ref elk_device_write "elk_device_write()". Both take the table and the first address of the point.
- **Python.** The same, with the `Sine`, `Lag` and `Noise` classes (dicts work too) in the point dictionaries, `ctx.endpoints[0]` for the endpoint of the description, \ref elk::core::Device::get_value "Device.get_value()" and \ref elk::core::Device::set_value "Device.set_value()". The server runs on its own thread, and the loop of the script is the plant. `Ctrl-C` ends the script.

If you load `pump-station.scm` with `elk_load_config()` / `Context.load_config()` in a C or Python
program instead, you get the same station from the file, machines included: use whichever you prefer.
The loop works the same on a device loaded from a file without machines, such as `station.scm` of step 2 (the points are there, so only the loop is yours).
The machines of a config advance on every step of the `elk` program, not only when a request arrives; a
program that wants its computing to run at the moment of a request does it in an
[access hook](../library/library-device.md#machines-and-actions-in-code) instead of its loop.

## Watch it run

Start the server of your route: `./elk pump-station.scm`, `./simulate` (build `simulate.c` as in the
[start page](tutorial-start.md#before-you-start)) or `PYTHONPATH=python python3 simulate.py`. Then watch
the tank level from a second terminal. `--watch 1` repeats the read every second:

```bash
./tools/modbus_probe.py --watch 1 input 0 2 --as float32
```

```text
[2.5212600231170654]
[2.5412800312042236]
[2.5612800121307373]
[2.581279993057251]
```

The level climbs 0.02 m per second. In auto mode it passes 2.8 m, the setpoint plus 0.3 m, after about 15
seconds: the pump starts and the level falls 0.04 m per second until it reaches 2.2 m, where the pump stops
and the level climbs again. The other values:

```bash
./tools/modbus_probe.py discrete 0 3                 # high alarm, low alarm, pump running
./tools/modbus_probe.py input 2 2 --as float32       # outflow, m3/h
./tools/modbus_probe.py input 20 2 --as u32          # wall clock
```

The outflow wanders around 40 and the wall clock counts seconds since 1970. (This step leaves out the
inlet temperature ramp, the event log and the FIFO of step 2.)

## Start the pump by hand

Switch to manual mode (mode 2) and set the run command coil. The pump starts and the motor current climbs
towards 12 A, which is 120 in tenths of an ampere:

```bash
./tools/modbus_probe.py write-reg 2 2        # mode 2 = manual
./tools/modbus_probe.py write-coil 0 on      # run command
./tools/modbus_probe.py discrete 2 1         # pump running
./tools/modbus_probe.py --watch 1 input 4 1  # motor current, 0.1 A
```

```text
ok
ok
[1]
[0]
[58]
[86]
[102]
[112]
[117]
```

The two `ok` are the writes and `[1]` is "pump running". The motor current follows the pump with the `lag`,
over a few seconds.

Writes a real device would refuse are refused here too: a write to the read-only site name, to an address
with no point, or to the tank level, which the machine (or the host program) owns, answers `error:
exception 0x02: illegal data address`. Writing a point that moves by itself with a ramp, sine or clock
freezes it at the written value, which is how a test changes a sensor ([client
writes](../config/behaviours/client-writes.md)).

## Who owns a point

A point that a machine or the host program writes belongs to it, and a client write to it fails with
exception 02: the simulation stays in control. In C and Python this is the difference between the two ways
to change a value from the host:

| | `set_value` | `write` |
|---|---|---|
| Address | first address of a point, a decoded number | raw registers |
| Works on read-only points, inputs, discrete inputs | yes | yes |
| Afterwards a client write to the point | refused with exception 02 | allowed as before |
| A ramp | stops | becomes static |

Use `set_value` (@ref elk_device_write "elk_device_write()", \ref elk::core::Device::set_value "Device.set_value()") for what a sensor would
measure, and `write` (@ref elk_device_write_registers "elk_device_write_registers()", \ref elk::core::Device::write "Device.write()") when the host should act like a client. Details: [the host
side in C](../library/library-simulate.md) and [in Python](../python/python-simulate.md).

A config can also run statements when a client reads or writes a point, for example a counter that
increases at every read: [point actions](../config/actions/index.md). Step 4 shows them next to the
hooks and point callbacks that do the same in C and Python.

## Next

The station now behaves like a plant: the tank fills, the pump follows its mode, and the alarms and the motor current follow along. Next, you will make it refuse what the real PLC would refuse.

- [Step 4: Guard clients and keep records](tutorial-guard.md)
