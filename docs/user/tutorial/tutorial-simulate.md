# Step 3: Make it behave

> **Summary:** Make the station move like a plant: the tank fills, the pump runs in auto or manual mode, the alarms follow the level and the motor current follows the pump, described in the config or computed by your own program.

So far every value is fixed. The *process* behind the tables (water in, water out, a motor drawing
current) is yours to model. All three routes can describe it and let mogbus compute it, at the moment a
request arrives; nothing runs between requests:

- **Scheme / Bash**: the config file holds the behaviours of the points (sine, lag, noise, clock) and two *machines*, small state machines that own some points.
- **C**: the program adds the same behaviours as points ([`mogbus_point_t`](../library/library-device.md#behaviours)) and hands the machines to the device as config text with @ref mogbus_device_add_forms "mogbus_device_add_forms()".
- **Python**: the same, with `add_point(sine=..., lag=..., noise=...)` and \ref mogbus::core::Device::add_forms "Device.add_forms()".

Machines are a small language of their own, so C and Python do not have a second way to write them: the
text is the same on all three routes. A C or Python program can also be the plant itself and write the
measurements with `set_value` ([below](#computing-the-process-in-your-own-code)).

All routes model the same plant:

- The tank gains 2 cm per second while the pump is stopped and loses 4 cm per second while it runs.
- Mode 0 (off): the pump is stopped. Mode 1 (auto): it starts when the level is more than 0.3 m above the setpoint and stops when the level is more than 0.3 m below it. Mode 2 (manual): it follows the run command coil.
- The high-level alarm is on above 4 m, the low-level alarm below 1 m.
- The motor current is 12 A while the pump runs.

## The model

Save this as `pump-station.scm`. It is the device of step 1 with live values and two *machines*. The C
and Python programs below build the same device in code.

```scheme
; pump-station.scm - the pump station of step 1 with live values and a process behind them.

(server (mode tcp) (port 1502) (seed 7))

(device
  (name "Pump station")
  (unit-id 1)

  ; Holding registers, coil and discrete inputs: as in step 1.
  (holding 0 (type float32) (static 2.5))      ; level setpoint in metres
  (holding 2 (type u16) (static 1))            ; mode: 0 off, 1 auto, 2 manual
  (holding 10 (type string) (length 8) (access read-only) (static "NORTH-01"))
  (coil 0)                                     ; pump run command (manual mode)
  (discrete 0)                                 ; high-level alarm, set by the alarms machine
  (discrete 1)                                 ; low-level alarm, set by the alarms machine
  (discrete 2)                                 ; pump running, set by the pump machine

  ; Tank level in metres and pump run time in seconds: the pump machine below writes them.
  (input 0 (type float32) (static 2.5))
  (input 10 (type u32) (static 0))

  ; Outflow in m3/h: 40 plus or minus 6 over a two-minute period, with some random noise.
  (input 2 (type float32)
    (sine (offset 40) (amplitude 6) (period-ms 120000))
    (noise (amplitude 0.8) (every-ms 500) (distribution gaussian)))

  ; Motor current in tenths of an ampere: heads for 12.0 A (120) while "pump running" is on
  ; and back to 0 when it is off, closing 63% of the gap every 1.5 seconds.
  (input 4 (type u16)
    (lag (target (discrete 2)) (tau-ms 1500) (gain 120))
    (noise (amplitude 2) (every-ms 250)))

  ; Wall clock, seconds since 1970.
  (input 20 (type u32) (clock unix))

  ; The pump. The tank gains 2 cm per second while the pump is stopped and loses 4 cm per
  ; second while it runs. (elapsed-ms) is the time since the machine last ran.
  (machine pump
    (initial stopped)
    (var seconds 0)

    (state stopped
      (on-enter (set! (discrete 2) #f))
      (on-tick (set! (input 0) (min 5 (+ (input 0) (/ (* 0.02 (elapsed-ms)) 1000))))))
    (state running
      (on-enter (set! (discrete 2) #t))
      (on-tick (set! (input 0) (max 0 (- (input 0) (/ (* 0.04 (elapsed-ms)) 1000))))
               (set! seconds (+ seconds (/ (elapsed-ms) 1000)))
               (set! (input 10) seconds)))

    ; Start: auto mode (holding 2 = 1) and the level above setpoint + 0.3 m, or manual mode
    ; (holding 2 = 2) and the run command coil on.
    (transition stopped running
      (when (or (and (= (holding 2) 1) (> (input 0) (+ (holding 0) 0.3)))
                (and (= (holding 2) 2) (coil 0)))))
    ; Stop: mode off, or auto mode and the level below setpoint - 0.3 m, or manual mode and
    ; the run command off.
    (transition running stopped
      (when (or (= (holding 2) 0)
                (and (= (holding 2) 1) (< (input 0) (- (holding 0) 0.3)))
                (and (= (holding 2) 2) (not (coil 0)))))))

  ; The alarms: high above 4 m, low below 1 m.
  (machine alarms
    (initial watching)
    (state watching
      (on-tick (set! (discrete 0) (> (input 0) 4))
               (set! (discrete 1) (< (input 0) 1))))))
```

```c
/* simulate.c - build the pump station with live values and a process behind them, and serve it. */
#include <stdio.h>
#include "mogbus.h"

/* The control logic, written in the language of the config: two machines. The text is what goes
 * inside a (device ...) form, so it is the same as the machines of pump-station.scm. */
static const char* const MACHINES =
	"(machine pump\n"
	"  (initial stopped)\n"
	"  (var seconds 0)\n"
	"  (state stopped\n"
	"    (on-enter (set! (discrete 2) #f))\n"
	"    (on-tick (set! (input 0) (min 5 (+ (input 0) (/ (* 0.02 (elapsed-ms)) 1000))))))\n"
	"  (state running\n"
	"    (on-enter (set! (discrete 2) #t))\n"
	"    (on-tick (set! (input 0) (max 0 (- (input 0) (/ (* 0.04 (elapsed-ms)) 1000))))\n"
	"             (set! seconds (+ seconds (/ (elapsed-ms) 1000)))\n"
	"             (set! (input 10) seconds)))\n"
	"  (transition stopped running\n"
	"    (when (or (and (= (holding 2) 1) (> (input 0) (+ (holding 0) 0.3)))\n"
	"              (and (= (holding 2) 2) (coil 0)))))\n"
	"  (transition running stopped\n"
	"    (when (or (= (holding 2) 0)\n"
	"              (and (= (holding 2) 1) (< (input 0) (- (holding 0) 0.3)))\n"
	"              (and (= (holding 2) 2) (not (coil 0)))))))\n"
	"(machine alarms\n"
	"  (initial watching)\n"
	"  (state watching\n"
	"    (on-tick (set! (discrete 0) (> (input 0) 4))\n"
	"             (set! (discrete 1) (< (input 0) 1)))))\n";

int
main(void)
{
	mogbus_t* ctx = NULL;
	mogbus_device_t* dev = NULL;
	mogbus_server_t* server = NULL;

	if (mogbus_create(&ctx) != MOGBUS_OK)
	{
		fprintf(stderr, "error: %s\n", mogbus_last_error(NULL));
		return 1;
	}
	if (mogbus_add_device(ctx, 1, "Pump station", &dev) != MOGBUS_OK)
	{
		fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
		return 1;
	}

	mogbus_point_t points[] = {
		/* As in step 1: the points a client writes, and the ones the machines drive. */
		{ .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_F32, .value = 2.5 },  /* setpoint, m */
		{ .space = MOGBUS_HOLDING, .address = 2, .type = MOGBUS_TYPE_U16, .value = 1 },    /* mode */
		{ .space = MOGBUS_HOLDING, .address = 10, .type = MOGBUS_TYPE_STRING, .length = 8,
		  .text = "NORTH-01", .read_only = true },                                         /* site name */
		{ .space = MOGBUS_COIL, .address = 0, .type = MOGBUS_TYPE_BOOL },                  /* run command */
		{ .space = MOGBUS_DISCRETE, .address = 0, .type = MOGBUS_TYPE_BOOL },              /* high alarm */
		{ .space = MOGBUS_DISCRETE, .address = 1, .type = MOGBUS_TYPE_BOOL },              /* low alarm */
		{ .space = MOGBUS_DISCRETE, .address = 2, .type = MOGBUS_TYPE_BOOL },              /* pump running */
		{ .space = MOGBUS_INPUT, .address = 0, .type = MOGBUS_TYPE_F32, .value = 2.5 },    /* level, m */
		{ .space = MOGBUS_INPUT, .address = 10, .type = MOGBUS_TYPE_U32, .value = 0 },     /* run seconds */

		/* Outflow in m3/h: 40 plus or minus 6 over a two-minute period, with some gaussian noise. */
		{ .space = MOGBUS_INPUT, .address = 2, .type = MOGBUS_TYPE_F32, .kind = MOGBUS_POINT_SINE,
		  .sine = { .offset = 40, .amplitude = 6, .period_ms = 120000 },
		  .noise = { .amplitude = 0.8, .every_ms = 500, .gaussian = true } },

		/* Motor current in tenths of an ampere: heads for 12.0 A (120) while "pump running" is on
		 * and back to 0 when it is off, closing 63% of the gap every 1.5 seconds. */
		{ .space = MOGBUS_INPUT, .address = 4, .type = MOGBUS_TYPE_U16, .kind = MOGBUS_POINT_LAG,
		  .lag = { .target_is_point = true, .target_space = MOGBUS_DISCRETE, .target_address = 2,
			   .tau_ms = 1500, .gain = 120 },
		  .noise = { .amplitude = 2, .every_ms = 250 } },

		/* Wall clock, seconds since 1970. */
		{ .space = MOGBUS_INPUT, .address = 20, .type = MOGBUS_TYPE_U32, .kind = MOGBUS_POINT_CLOCK,
		  .clock_field = MOGBUS_CLOCK_UNIX },
	};

	for (size_t i = 0; i < sizeof points / sizeof points[0]; i++)
	{
		if (mogbus_device_add_point(dev, &points[i]) != MOGBUS_OK)
		{
			fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
			return 1;
		}
	}

	/* The machines drive points that exist now, so they are added last. */
	if (mogbus_device_add_forms(dev, MACHINES) != MOGBUS_OK)
	{
		fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
		return 1;
	}

	/* seed 7 makes the random parts repeat on every run. */
	mogbus_server_options_t options = mogbus_server_options_defaults();

	options.seed = 7;
	if (mogbus_server_create(ctx, &options, &server) != MOGBUS_OK)
	{
		fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
		return 1;
	}

	while (mogbus_server_step(server, 100) == MOGBUS_STEP_CONTINUE)
	{
	}

	mogbus_destroy(ctx);
	return 0;
}
```

```python
# simulate.py - build the pump station with live values and a process behind them, and serve it.
import time
import mogbus

# The control logic, written in the language of the config: two machines. The text is what goes
# inside a (device ...) form, so it is the same as the machines of pump-station.scm.
MACHINES = """
(machine pump
  (initial stopped)
  (var seconds 0)
  (state stopped
    (on-enter (set! (discrete 2) #f))
    (on-tick (set! (input 0) (min 5 (+ (input 0) (/ (* 0.02 (elapsed-ms)) 1000))))))
  (state running
    (on-enter (set! (discrete 2) #t))
    (on-tick (set! (input 0) (max 0 (- (input 0) (/ (* 0.04 (elapsed-ms)) 1000))))
             (set! seconds (+ seconds (/ (elapsed-ms) 1000)))
             (set! (input 10) seconds)))
  (transition stopped running
    (when (or (and (= (holding 2) 1) (> (input 0) (+ (holding 0) 0.3)))
              (and (= (holding 2) 2) (coil 0)))))
  (transition running stopped
    (when (or (= (holding 2) 0)
              (and (= (holding 2) 1) (< (input 0) (- (holding 0) 0.3)))
              (and (= (holding 2) 2) (not (coil 0)))))))
(machine alarms
  (initial watching)
  (state watching
    (on-tick (set! (discrete 0) (> (input 0) 4))
             (set! (discrete 1) (< (input 0) 1)))))
"""

with mogbus.Context() as ctx:
    dev = ctx.add_device(1, "Pump station")

    # As in step 1: the points a client writes, and the ones the machines drive.
    dev.add_point("holding", 0, "f32", 2.5)   # level setpoint in metres
    dev.add_point("holding", 2, "u16", 1)     # mode: 0 off, 1 auto, 2 manual
    dev.add_point("holding", 10, "string", length=8, text="NORTH-01", read_only=True)
    dev.add_point("coil", 0, "bool", 0)       # pump run command
    dev.add_point("discrete", 0, "bool", 0)   # high-level alarm
    dev.add_point("discrete", 1, "bool", 0)   # low-level alarm
    dev.add_point("discrete", 2, "bool", 0)   # pump running
    dev.add_point("input", 0, "f32", 2.5)     # tank level in metres
    dev.add_point("input", 10, "u32", 0)      # pump run time in seconds

    # Outflow in m3/h: 40 plus or minus 6 over a two-minute period, with some gaussian noise.
    dev.add_point("input", 2, "f32", sine=mogbus.Sine(40, 6, 120000),
                  noise=mogbus.Noise(0.8, every_ms=500, distribution="gaussian"))
    # Motor current in tenths of an ampere: heads for 12.0 A (120) while "pump running" is on
    # and back to 0 when it is off, closing 63% of the gap every 1.5 seconds.
    dev.add_point("input", 4, "u16", lag=mogbus.Lag(("discrete", 2), 1500, gain=120),
                  noise=mogbus.Noise(2, every_ms=250))
    # Wall clock, seconds since 1970.
    dev.add_point("input", 20, "u32", clock="unix")

    # The machines drive points that exist now, so they are added last.
    dev.add_forms(MACHINES)

    try:
        # seed 7 makes the random parts repeat on every run.
        with ctx.serve(mogbus.ServerOptions(port=1502, seed=7)).start():
            while True:  # the server runs on its own thread; show the tank once a second
                time.sleep(1)
                print(f"level {dev.get_value('input', 0):.2f} m, "
                      f"pump {'running' if dev.get_value('discrete', 2) else 'stopped'}")
    except KeyboardInterrupt:
        pass             # Ctrl-C ends the script; the with blocks have closed everything
```

- **Scheme / Bash.** `sine` and `noise` make the outflow wander around 40 m3/h, and `lag` makes the motor current follow the "pump running" bit like a real motor ([`sine`](../config/behaviours/sine.md), [`noise`](../config/behaviours/noise.md), [`lag`](../config/behaviours/lag.md), [`clock`](../config/behaviours/clock.md)). `(seed 7)` makes the random parts repeat on every run ([`seed`](../config/server/seed.md)). The `pump` machine is the control logic: its `transition` lines read the mode, the setpoint and the coil that a client can write, and `elapsed-ms` is the time since the machine last ran, so the result does not depend on how often a client polls. See [machines](../config/machines/index.md) and [expressions](../config/machines/expressions.md).
- **C.** The behaviours are fields of the point: `.kind = MOGBUS_POINT_SINE` with `.sine`, `.kind = MOGBUS_POINT_LAG` with `.lag` (here following the discrete input 2, the "pump running" bit), and `.noise`, which also works on a static, ramp or lag point. A lag with no `gain` set has gain 1; here `.gain = 120` turns the bit into tenths of an ampere. @ref mogbus_device_add_forms "mogbus_device_add_forms()" reads the text of the machines with the config parser and adds them to the device: the points they name must exist, so it comes after the points. `options.seed` is the `(seed 7)` of the config.
- **Python.** The same, with the `Sine`, `Lag` and `Noise` classes (dicts work too) and \ref mogbus::core::Device::add_forms "Device.add_forms()". The server runs on its own thread, and the loop of the script only prints the tank. `Ctrl-C` ends the script.

If you load `pump-station.scm` with `mogbus_load_config()` / `Context.load_config()` in a C or Python
program instead, you get the same station from the file: use whichever you prefer.

## Watch it run

Start the server of your route: `./mogbus pump-station.scm`, `./simulate` (build `simulate.c` as in the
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
inlet temperature ramp, the event log and the FIFO of step 1.)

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

## Computing the process in your own code

A C or Python program can also be the plant: it loads `station.scm` of step 1 (fixed values, no
machines), computes the process itself between two passes of its server loop, and publishes the
measurements with `set_value`. This is how a host program plays the part of a physical plant that is more
than a few formulas, for example a simulation that already exists in your language. It is an alternative
to the machines above, not an addition: use one or the other for a point. The config route has no
equivalent, because the machines are its way to do the same.

```c
/* host_loop.c - serve the pump station and run its process from the host program. */
#include <stdbool.h>
#include <stdio.h>
#include "mogbus.h"

int
main(void)
{
	mogbus_t* ctx = NULL;
	mogbus_server_t* server = NULL;
	mogbus_device_t* dev = NULL;

	if (mogbus_create(&ctx) != MOGBUS_OK)
	{
		fprintf(stderr, "error: %s\n", mogbus_last_error(NULL));
		return 1;
	}
	if (mogbus_load_config(ctx, "station.scm") != MOGBUS_OK)
	{
		fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
		return 1;
	}
	dev = mogbus_find_device(ctx, 1); /* the device with unit id 1 */

	mogbus_server_options_t options = mogbus_server_options_defaults();

	if (mogbus_server_create(ctx, &options, &server) != MOGBUS_OK)
	{
		fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
		return 1;
	}

	/* The state of the process, kept by the program. */
	double level = 2.5;      /* tank level in metres */
	bool pump = false;       /* true while the pump runs */
	double run_seconds = 0;  /* how long the pump has run */
	uint64_t last_ms = mogbus_now_ms();

	while (mogbus_server_step(server, 100) == MOGBUS_STEP_CONTINUE)
	{
		/* Seconds since the previous pass of this loop. */
		uint64_t now_ms = mogbus_now_ms();
		double seconds = (double)(now_ms - last_ms) / 1000.0;

		last_ms = now_ms;

		/* What a client may have written: the setpoint (holding 0), the mode (holding 2)
		 * and the run command (coil 0). The calls below can only fail when no point starts
		 * at the address, and the points of step 1 are there, so the results are not checked. */
		double setpoint = 0;
		double mode = 0;
		double run_command = 0;

		mogbus_device_get_value(dev, MOGBUS_HOLDING, 0, &setpoint);
		mogbus_device_get_value(dev, MOGBUS_HOLDING, 2, &mode);
		mogbus_device_get_value(dev, MOGBUS_COIL, 0, &run_command);

		/* Does the pump run? Mode 0 is off, 1 is auto (start 0.3 m above the setpoint, stop
		 * 0.3 m below it), 2 is manual (follow the run command). */
		if (mode == 0)
			pump = false;
		if (mode == 1 && level > setpoint + 0.3)
			pump = true;
		if (mode == 1 && level < setpoint - 0.3)
			pump = false;
		if (mode == 2)
			pump = run_command != 0;

		/* The tank gains 2 cm per second, and loses 4 cm per second while the pump runs. */
		level += (pump ? -0.04 : 0.02) * seconds;
		if (level < 0)
			level = 0;
		if (level > 5)
			level = 5;
		if (pump)
			run_seconds += seconds;

		/* Publish what a sensor would measure. Clients can read these but not write them. */
		mogbus_device_set_value(dev, MOGBUS_INPUT, 0, level);                    /* level, m */
		mogbus_device_set_value(dev, MOGBUS_INPUT, 4, pump ? 120 : 0);           /* motor 12.0 A */
		mogbus_device_set_value(dev, MOGBUS_INPUT, 10, run_seconds);             /* run time, s */
		mogbus_device_set_value(dev, MOGBUS_DISCRETE, 0, level > 4);             /* high alarm */
		mogbus_device_set_value(dev, MOGBUS_DISCRETE, 1, level < 1);             /* low alarm */
		mogbus_device_set_value(dev, MOGBUS_DISCRETE, 2, pump);                  /* pump running */
	}

	mogbus_destroy(ctx);
	return 0;
}
```

```python
# host_loop.py - serve the pump station and run its process from the script.
import time
import mogbus

with mogbus.Context() as ctx:
    ctx.load_config("station.scm")
    dev = ctx.find_device(1)  # the device with unit id 1

    level = 2.5               # tank level in metres
    pump = False              # True while the pump runs
    run_seconds = 0.0         # how long the pump has run
    last = time.monotonic()

    try:
        with ctx.serve(mogbus.ServerOptions(port=1502)).start():  # serves on a background thread
            while True:
                time.sleep(0.1)
                now = time.monotonic()
                seconds = now - last   # seconds since the previous pass of this loop
                last = now

                # What a client may have written: the setpoint (holding 0), the mode (holding 2)
                # and the run command (coil 0).
                setpoint = dev.get_value("holding", 0)
                mode = dev.get_value("holding", 2)
                run_command = dev.get_value("coil", 0)

                # Does the pump run? Mode 0 is off, 1 is auto (start 0.3 m above the setpoint,
                # stop 0.3 m below it), 2 is manual (follow the run command).
                if mode == 0:
                    pump = False
                if mode == 1 and level > setpoint + 0.3:
                    pump = True
                if mode == 1 and level < setpoint - 0.3:
                    pump = False
                if mode == 2:
                    pump = run_command != 0

                # The tank gains 2 cm per second, and loses 4 cm per second while the pump runs.
                level += (-0.04 if pump else 0.02) * seconds
                level = min(max(level, 0.0), 5.0)
                if pump:
                    run_seconds += seconds

                # Publish what a sensor would measure. Clients can read these but not write them.
                dev.set_value("input", 0, level)                  # level, m
                dev.set_value("input", 4, 120 if pump else 0)     # motor current, 12.0 A
                dev.set_value("input", 10, run_seconds)           # run time, s
                dev.set_value("discrete", 0, level > 4)           # high alarm
                dev.set_value("discrete", 1, level < 1)           # low alarm
                dev.set_value("discrete", 2, pump)                # pump running
    except KeyboardInterrupt:
        pass                  # Ctrl-C ends the script; the with blocks have closed everything
```

- **C.** `host_loop.c` loads `station.scm` of step 1 (without machines) and does the computing itself, between two calls of @ref mogbus_server_step "mogbus_server_step()". It reads what a client may have written with @ref mogbus_device_get_value "mogbus_device_get_value()" and publishes the measurements with @ref mogbus_device_set_value "mogbus_device_set_value()". Both take the table and the first address of the point.
- **Python.** `host_loop.py` does the same, with \ref mogbus::core::Device::get_value "Device.get_value()" and \ref mogbus::core::Device::set_value "Device.set_value()". The server runs on its own thread, and the loop of the script is the plant. `Ctrl-C` ends the script.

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

Use `set_value` (@ref mogbus_device_set_value "mogbus_device_set_value()", \ref mogbus::core::Device::set_value "Device.set_value()") for what a sensor would
measure, and `write` (@ref mogbus_device_write "mogbus_device_write()", \ref mogbus::core::Device::write "Device.write()") when the host should act like a client. Details: [the host
side in C](../library/library-simulate.md) and [in Python](../python/python-simulate.md).

A config can also run statements when a client reads or writes a point, for example a counter that
increases at every read: [point actions](../config/actions/index.md). Step 4 shows them, and C and Python
add them with `add_forms` like machines.

## Next

- [Step 4: Guard clients and keep records](tutorial-guard.md)
