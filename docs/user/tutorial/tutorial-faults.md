# Step 5: Break it on purpose

> **Summary:** Make the station slow, silent or wrong the way a real PLC sometimes is: faults in the config, set from C and Python, scripted failures that repeat on every run, and the HTTP control API that sets faults and sensor values from outside while the server runs.

In this step we make the station fail the way a real PLC sometimes does: slow, silent or wrong. elk
injects faults: late answers, dropped answers, exceptions, corrupted frames, disconnects, restarts and a
failing sensor. A fault acts on the answer, never on how a request is processed. You can set one in three
ways, and they do the same:

- In the **config file**, as a `(fault ...)` form of the device.
- From a **C or Python program**, with `elk_set_fault()` / `Device.set_fault()` on the device it holds. Every option of the config form is a field or an argument.
- At **run time from outside**, through the HTTP control API: a shell with `curl`, a test in any language. This works for a server started by the `elk` program, by a C program or by a Python script.

## A fault in the config

A fault is part of a device, one per kind. This one makes 2 percent of the answers arrive 800 ms late.
It goes inside the `(device ...)` form of your config, after the machines (the file
[`pump-station.scm`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/tutorial/pump-station.scm)
has it):

```scheme
  ; One answer in fifty arrives 800 ms late, like a busy PLC.
  (fault (kind delay) (delay-ms 800) (percent 2))
```

A delayed answer does not block the other clients. A random fault like this one is different on every
run. For a test that must fail the same way every time, use a [schedule](../config/faults/schedule.md)
(up to 8 steps, not repeating). This makes the sensors fail five seconds after the start, for the next 100
requests:

```scheme
  (fault (kind sensor-disconnect)
    (schedule (step (after-ms 5000) (count 100))))
```

[`sensor-disconnect`](../config/faults/sensor-disconnect.md) answers reads of input registers and
discrete inputs with exception 04 while it fires, then they work again. All the kinds are in the [fault
reference](../config/faults/index.md).

## The same faults from code

A program that holds the device sets the same two faults with one call each. The programs load
`station.scm` of step 2 (the faults are not in that file), set the faults and serve:

```c
/* faults.c - serve the pump station with two faults set from code. */
#include <stdio.h>
#include "elk.h"

int
main(void)
{
	elk_t* ctx = NULL;
	const char* server = NULL;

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

	const char* dev = "pump-station"; /* the first device of the config */

	/* One answer in fifty (2 percent) arrives 800 ms late, like a busy PLC. Start from the
	 * defaults of the kind (every answer, no schedule), then change what you need. */
	elk_fault_t late = { .kind = ELK_FAULT_DELAY };

	late.delay_ms = 800;
	late.percent = 2;

	/* The sensors fail five seconds after the start, for the next 100 requests. A schedule
	 * replaces the percent: its steps are (wait in ms, number of requests). */
	elk_fault_t outage = { .kind = ELK_FAULT_SENSOR_DISCONNECT };

	outage.percent = 0;
	outage.schedule_count = 1;
	outage.schedule[0].after_ms = 5000;
	outage.schedule[0].count = 100;

	if (elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_DEVICE, dev }, &late) != ELK_OK
	    || elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_DEVICE, dev }, &outage) != ELK_OK)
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
# faults.py - serve the pump station, set faults from the script and see what a client gets.
import elk

with elk.Context.build(elk.load_config("station.scm")) as ctx:
    dev = ctx.find_device(1)  # the device with unit id 1

    # One answer in fifty (2 percent) arrives 800 ms late, like a busy PLC.
    dev.set_fault("delay", delay_ms=800, percent=2)

    # The sensors fail five seconds after the start, for the next 100 requests. A schedule
    # replaces the percent: its steps are (wait in ms, number of requests).
    dev.set_fault("sensor-disconnect", schedule=[(5000, 100)])

    with ctx.endpoints[0].start():
        with elk.Client(port=1502, unit=1) as plc:
            # Make every answer an exception 06 (endpoint device busy).
            dev.set_fault("error", code=6)
            try:
                plc.read("holding", 0, "u16", count=2)
            except elk.ModbusException as exc:
                print("with the fault: exception", exc.code)

            # Clear the fault: the station answers normally again.
            dev.clear_fault("error")
            print("without the fault:", plc.read("holding", 0, "u16", count=2))
            print("faults on the device:", sorted(dev.info().faults))
```

- **Scheme / Bash.** The two `(fault ...)` forms above, in the `(device ...)` form.
- **C.** An @ref elk_fault_t "elk_fault_t" with only its `kind` set is the default of that kind (every answer, no schedule; a `percent` of 0 means 100); set the fields the kind needs (`delay_ms`, `code`) and `percent` or a `schedule`. @ref elk_set_fault "elk_set_fault()" checks the fault like the config loader does (a delay needs `delay_ms` from 1 to 60000, an error fault takes an optional `code`, a schedule excludes a percent, and so on) and replaces the fault of that kind the device had (the corrupt kinds `ELK_FAULT_CORRUPT_PDU`, `ELK_FAULT_CORRUPT_REGISTER` and `ELK_FAULT_CORRUPT_CHECKSUM` share one slot); @ref elk_clear_fault "elk_clear_fault()" removes it and fails with `ELK_ERR_INVALID` when that kind is not set. The change applies from the next request.
- **Python.** \ref elk::core::Device::set_fault "Device.set_fault()" takes the kind (a name or a `FaultKind`) and the options of the config form as arguments: `percent`, `delay_ms`, `down_ms`, `code` and `schedule`, a list of `(after_ms, count)` steps. \ref elk::core::Device::clear_fault "Device.clear_fault()" removes the fault (`ElkError` when it is not set). A mistake raises `ElkError` with the reason.
- **Describing it up front.** A program that describes its whole context as data (step 1) puts the same faults in the description: the `faults` of an `elk_device_options_t` (Python `BuildDevice(faults={"delay": {...}})`) and of an `elk_endpoint_options_t`. The calls above are for changing a device that is already running.

The Python script is its own client and prints:

```text
with the fault: exception 6
without the fault: [16416, 0]
faults on the device: ['delay', 'sensor-disconnect']
```

For the Scheme and C routes, a server runs in one terminal and a client in a second. With the faults of
this page, a read of the input registers works for the first five seconds and then answers exception 04
for the next 100 requests:

```bash
./tools/modbus_probe.py input 0 2 --as float32   # at once
sleep 5
./tools/modbus_probe.py input 0 2 --as float32   # five seconds after the start
```

```text
[2.5]
error: exception 0x04: server device failure
```

A fault set from code is checked against the endpoints of the context that already serve the device: a
`disconnect` fault is refused on a UDP or serial endpoint (there is no connection to close), and a
`checksum` corruption on Modbus TCP or UDP (the frames have no checksum). The same rules apply to the
config and to the control API. The options of every kind are in the [fault reference](../config/faults/index.md).

## Change it while it runs

The code above changes the device from inside the program that owns it. The
[control API](../observability/api/control-api.md) changes the running server from outside, from a test
or a shell. It has no password, so it is off by default: you switch it on with the HTTP endpoint, and it should stay on
`127.0.0.1`.

For the Scheme / Bash route, add the endpoint to the `(endpoint ...)` form of the config (the full file has
it) and start `./elk pump-station.scm`. For C and Python, set the options of the server:

```scheme
(endpoint "tcp" (transport tcp) (port 1502) (seed 7)
  (http (port 9102) (control on)))
```

```c
/* control.c - serve the pump station with the HTTP control API switched on. */
#include <stdio.h>
#include "elk.h"

int
main(void)
{
	elk_t* ctx = NULL;
	const char* server = NULL;

	elk_t* config = NULL;	/* reads the file: what it returns lives in this context */
	elk_options_t loaded;

	if (elk_create(&config) != ELK_OK
	    || elk_load_config(config, ELK_CONFIG_FILE, "station.scm", &loaded) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(config));
		return 1;
	}

	/* Start from the endpoint of station.scm (Modbus TCP on 127.0.0.1:1502) and add the HTTP
	 * side to it. */
	if (loaded.endpoint_count == 0)
	{
		fprintf(stderr, "error: station.scm has no endpoint
");
		return 1;
	}

	elk_endpoint_options_t options = loaded.endpoints[0];

	/* The HTTP endpoint on 127.0.0.1:9102 with the control API under /api/. The control API has
	 * no password: keep it on 127.0.0.1. */
	options.http_address = "127.0.0.1";
	options.name = "tcp";
	options.http_port = 9102;
	options.http_control = true;

	loaded.endpoints = &options;	/* build with the endpoint as we changed it */
	loaded.endpoint_count = 1;

	if (elk_build(&loaded, &ctx) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	server = options.name;

	while (elk_step(ctx, 100) == ELK_OK)
	{
	}

	elk_destroy(ctx);
	elk_destroy(config);
	return 0;
}
```

```python
# control.py - serve the pump station, then break it from the outside with the HTTP control API.
import urllib.request
import elk

BASE = "http://127.0.0.1:9102"  # the HTTP endpoint of the server below


def control(method, path, body=None):
    """Sends one request to the control API and returns the answer as text."""
    data = body.encode() if body else None
    request = urllib.request.Request(BASE + path, data=data, method=method)
    with urllib.request.urlopen(request, timeout=2) as answer:
        return answer.read().decode()


# Start from the endpoint of station.scm (Modbus TCP on 127.0.0.1:1502) and add the HTTP
# endpoint on 127.0.0.1:9102 with the control API under /api/. The control API has no
# password: keep it on 127.0.0.1.
config = elk.load_config("station.scm")
options = config.endpoints[0].options
options.http_address = "127.0.0.1"
options.http_port = 9102
options.http_control = True

with elk.Context.build(config) as ctx:
    with ctx.endpoints[0].start():
        with elk.Client(port=1502, unit=1) as plc:
            # Make every answer an exception 06 (endpoint device busy).
            control("PUT", "/api/devices/1/faults/error", '{"code": 6, "percent": 100}')
            try:
                plc.read("holding", 0, "u16", count=2)
            except elk.ModbusException as exc:
                print("with the fault: exception", exc.code)

            # Clear the fault: the station answers normally again.
            control("DELETE", "/api/devices/1/faults/error")
            print("without the fault:", plc.read("holding", 0, "u16", count=2))
```

The Python script uses the control API itself, with `urllib`, and prints:

```text
with the fault: exception 6
without the fault: [16416, 0]
```

From a shell, `curl` does the same for any of the three servers (start the server of your route first, the
C program is `control.c`). List the devices, then play the physical side: a
[value write](../observability/api/api-set-value.md) sets the decoded number of a point, like a sensor on
the host side.

```bash
curl -s localhost:9102/api/devices
curl -s -X PUT -d '{"value":4.5}' localhost:9102/api/devices/1/input/0/value
./tools/modbus_probe.py input 0 2 --as float32
```

```text
[{"unit":1,"name":"pump-station","points":{"coil":1,"discrete":3,"input":6,"holding":3}}]
{"ok":true}
[4.5]
```

(With `pump-station.scm` of step 3 the high-level alarm turns on, the `pump` machine starts the pump and the
level falls again from 4.5; with `station.scm` of step 2 it stays at 4.5.) Faults are set and cleared the same way ([set](../observability/api/api-set-fault.md),
[clear](../observability/api/api-clear-fault.md)). Here the test makes every answer exception 06 (endpoint
device busy), to find out what its client does, then clears the fault:

```bash
curl -s -X PUT -d '{"code":6,"percent":100}' localhost:9102/api/devices/1/faults/error
./tools/modbus_probe.py holding 2 1
curl -s -X DELETE localhost:9102/api/devices/1/faults/error
./tools/modbus_probe.py holding 2 1
```

```text
{"ok":true}
error: exception 0x06: server device busy
{"ok":true}
[1]
```

The same works for `delay`, `drop`, `corrupt` and the other kinds. See also [using the control API from
Python](../python/python-lifetimes.md#runtime-control).

## Next

You can now make the station slow, silent or wrong, and from outside the process too. Next, you will look at what your client does to it.

- [Step 6: Observe it](tutorial-observe.md)
