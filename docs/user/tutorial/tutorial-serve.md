# Step 2: Choose a protocol and serve it

> **Summary:** Choose how clients reach the station: serve it over Modbus TCP on port 1502, check that it answers and read it with a client, or publish it to an MQTT broker, or both.

The device of [step 1](tutorial-device.md) does not depend on a protocol. This step gives it one, and the
protocols below are equal choices: the SCADA of the site speaks Modbus, the data logger reads from an MQTT
broker. Each section stands alone, and you can follow either or both.

## Modbus TCP

### Give the points their places

A Modbus client sees a device only through four tables of up to 65536 addresses each (coils and discrete
inputs, which are on/off, and input and holding registers, which are 16-bit) plus, for the function codes
that are not tables, file records and FIFO queues. Only what we place exists: every other address is
undefined, and a client that touches it gets Modbus exception 02 (illegal data address). A device is reached
through its unit id, the address a client puts in its requests. So the file of step 1 changes in these
places, with the table and address of every point taken from the map of the
[start page](tutorial-start.md#the-station):

- The device gets `(id (modbus 1))`, its unit id.
- Each point gets `(id (modbus (TABLE ADDRESS)))`. A float32 takes two registers (the high word comes
  first, the usual layout), so the setpoint occupies holding 0 and 1.
- A mapped point can be read by a client, and a coil or holding register written, unless the point has
  an `(access ...)` that refuses it; the site name is `(access read-only)`, so
  a client that writes it gets exception 02. The bits are coils and discrete inputs, which are on/off
  already, so they lose their `(type bool)`.
- The event log is *file* 1 and the alarm history the *FIFO* queue 0, records that clients read with
  function codes 0x14, 0x15 and 0x18 ([`file`](../config/device/file.md), [`fifo`](../config/device/fifo.md)).
- The `(endpoint ...)` at the end says where to listen and with which transport (Modbus TCP here).

Here is the whole file. Save it as `station.scm` over the file of step 1, even if you follow the C or
Python route: the later steps load it.

```scheme
; station.scm - the pump station, for Modbus TCP.
; Addresses are Modbus addresses, counted from 0: address 0 of the holding table is the
; register a PLC manual calls 40001.

(device "pump-station"
  (id (modbus 1))
  (note "A tank, one pump and their alarms, as the SCADA of the site sees them")

  ; Settings: a client can read and write them.
  (point "level-setpoint" (id (modbus (holding 0))) (type float32) (static 2.5)
    (unit "m") (note "level the pump holds in auto mode (registers 0 and 1)"))
  (point "mode" (id (modbus (holding 2))) (type u16) (static 1)
    (range (min 0) (max 2)) (note "0 off, 1 auto, 2 manual"))
  (point "site-name" (id (modbus (holding 10))) (type string) (length 8) (static "NORTH-01")
    (note "8 registers of two characters, read-only") (access read-only))

  ; Command: an on/off point a client can switch.
  (point "run-command" (id (modbus (coil 0)))
    (note "starts and stops the pump in manual mode"))

  ; Alarms and status: on/off points a client can only read.
  (point "high-level-alarm" (id (modbus (discrete 0))))
  (point "low-level-alarm" (id (modbus (discrete 1))))
  (point "pump-running" (id (modbus (discrete 2))))

  ; Measurements: a client can only read them.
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

  ; Event log: file 1 has the records 0 and 1.
  (file 1 (record 0 0 0))

  ; Alarm history: FIFO 0, empty to start with.
  (fifo 0 (values)))

(endpoint "tcp" (port 1502))
```

In C and Python the same changes are the `id` and `access` fields and the `file_records` and
`fifos` of the device description ([points in C](../library/library-device.md), [points in
Python](../python/python-device.md)); the programs of the next steps load the file instead.

### Start the server

The endpoint of `station.scm` says where to listen. The default, and what the line writes out, is `127.0.0.1`
port 1502: only this computer can connect. Use the address `0.0.0.0` only when you want other computers to
reach the station. The device lists no endpoint, so the endpoint of the file serves it.

```bash
./elk station.scm
```

```c
/* serve.c - serve the pump station over Modbus TCP until the process is killed. */
#include <stdio.h>
#include "elk.h"

int
main(void)
{
	elk_t* ctx = NULL;
	const char* server = NULL;

	/* Read the device and the (endpoint ...) of station.scm: the device of step 1 with the
	 * places of this step, served on Modbus TCP, port 1502, from this computer only. */
	elk_t* config = NULL;	/* reads the file: what it returns lives in this context */
	elk_options_t loaded;

	if (elk_create(&config) != ELK_OK
	    || elk_load_config(config, ELK_CONFIG_FILE, "station.scm", &loaded) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(config));
		return 1;
	}

	/* Build the context from it: the device and the server, which opens its port. */
	if (elk_build(&loaded, &ctx) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	server = "tcp";	/* the id of the (endpoint ...) form */
	printf("serving unit 1 on 127.0.0.1:1502, press Ctrl-C to stop\n");

	/* The server only works while you call elk_step(): it accepts connections, reads
	 * requests and sends answers, waiting at most 100 ms for something to do. It returns
	 * ELK_OK as long as the server runs. */
	while (elk_step(ctx, 100) == ELK_OK)
	{
	}

	elk_destroy(ctx);
	elk_destroy(config);
	return 0;
}
```

```python
# serve.py - serve the pump station and read it with a Modbus client.
import elk

# Read the device and the (endpoint ...) of station.scm: the device of step 1 with the
# places of this step, served on Modbus TCP, port 1502, from this computer only.
config = elk.load_config("station.scm")
station = config.endpoints[0]

# Build the context from it: the device and the server, not started yet.
with elk.Context.build(config) as ctx:
    server = ctx.endpoints[0]

    # start() serves on a background thread, so the script can go on and be the client.
    with server.start():
        # A client for 127.0.0.1:1502; every call below talks to unit 1.
        with elk.Client(address="127.0.0.1", port=1502, unit=1) as plc:
            # Holding registers 0 and 1: the setpoint, a float32 in two registers.
            setpoint = plc.read("holding", 0, "f32")
            print(f"setpoint: {setpoint} m")

            # Holding registers 10 to 17: the site name, 8 registers of two characters.
            print("site name:", plc.read("holding", 10, "string", length=8))

            # Writing the read-only site name is refused with Modbus exception 02.
            try:
                plc.write("holding", 10, "u16", 0x4F4B)
            except elk.ModbusException as exc:
                print("write to the site name refused: exception", exc.code)

        print("health check:", elk.probe(station.options, 1, 1000))  # True while the server answers
```

- **Scheme / Bash.** The `elk` program reads the `(endpoint ...)` form of the file and serves until you press Ctrl-C. Add `--check` to validate the file without opening a port.
- **C.** @ref elk_load_config "elk_load_config()" reads the file and describes it as options, and @ref elk_build "elk_build()" makes the context from them and opens the ports of the endpoints: it fails with `ELK_ERR_LISTEN` when a port is in use. A program that has no config describes the endpoint as an @ref elk_endpoint_t "elk_endpoint_t" instead, with an `id` that the devices list, see [Serving from C](../library/library-serve.md). Your program runs the server itself with @ref elk_step "elk_step()"; the steps after this one put their own work in that loop. Ctrl-C ends the program at once: [step 8](tutorial-ship.md) shows a clean shutdown.
- **Python.** \ref elk::core::load_config "load_config()" reads the file and returns its description, with the endpoints in `endpoints`; \ref elk::core::Context::build "Context.build()" makes the context and the server from it (a program with no config makes one with \ref elk::core::Context::serve "Context.serve()", which takes `EndpointOptions` with an `id`). \ref elk::core::Endpoint::start "Endpoint.start()" runs the server on a background thread, so the script continues and can be a client of its own server.

The same device can be served over any other Modbus transport (UDP, RTU or ASCII over TCP, a serial line
or a PTY) by changing only the `transport` of the endpoint. For example, RTU frames over TCP:

```scheme
(endpoint "tcp" (modbus rtu) (port 1502))
```

The C and Python programs above read that line from the file, so they serve RTU over TCP without a
change.

[Transports](../transports/transports.md) lists the modes and what each one needs.

### Read it with a client

Any Modbus client can talk to `127.0.0.1:1502`, unit 1. The Python script above already is one: it reads the
setpoint (holding 0-1, a float32 in two registers) and the site name (holding 10-17), and tries to write
the read-only name. For the Scheme and C routes, a server runs in one terminal and a client in a second. For
the client, use the tiny Python tool `tools/modbus_probe.py` (no dependencies):

```bash
./tools/modbus_probe.py holding 0 2 --as float32     # setpoint
./tools/modbus_probe.py holding 10 8 --as string     # site name
./tools/modbus_probe.py discrete 0 3                 # high alarm, low alarm, pump running
./tools/modbus_probe.py input 0 2 --as float32       # tank level
./tools/modbus_probe.py write-reg 10 5               # write the read-only site name
```

```text
[2.5]
['NORTH-01']
[0, 0, 0]
[2.5]
error: exception 0x02: illegal data address
```

or, for the C route, a client program of your own. The C library has a client too:

```c
/* read.c - a Modbus client: read the pump station's setpoint and site name from the server. */
#include <stdio.h>
#include "elk.h"

int
main(void)
{
	elk_client_t* plc = NULL;

	/* The client defaults are TCP to 127.0.0.1:1502, the address of the server of this step. */
	elk_client_options_t options = { 0 };

	if (elk_client_open(&options, &plc) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	/* Holding registers 0 and 1 of unit 1: the setpoint, a float32 in two registers. */
	elk_target_t setpoint_at = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_F32 };
	elk_value_t setpoint = { 0 };

	if (elk_client_read(plc, &setpoint_at, &setpoint) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_client_last_error(plc));
		return 1;
	}
	printf("setpoint: %.1f m\n", setpoint.value.as_f32);

	/* Holding registers 10 to 17 of unit 1: the site name, 8 registers of two characters. */
	elk_target_t name_at = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_STRING, .length = 8 };
	char site[17] = "";
	elk_value_t name = { .text = site, .text_capacity = sizeof site };

	if (elk_client_read(plc, &name_at, &name) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_client_last_error(plc));
		return 1;
	}
	printf("site name: %s\n", site);

	/* Writing the read-only site name is refused with Modbus exception 02. */
	elk_target_t first_char = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_U16 };

	if (elk_client_write(plc, &first_char, &ELK_U16(0x4F4B)) != ELK_OK)
		printf("write to the site name refused: exception %u\n",
		       (unsigned)elk_modbus_last_exception(plc));

	elk_client_close(plc);
	return 0;
}
```

Build it like the server, start `./serve` in one terminal and run `./read` in another. It prints:

```text
setpoint: 2.5 m
site name: NORTH-01
write to the site name refused: exception 2
```

The Python script prints the same three lines then the
health check:

```text
setpoint: 2.5 m
site name: NORTH-01
write to the site name refused: exception 2
health check: True
```

A float32 takes two registers, so the setpoint is holding 0 and 1: the call reads both and decodes them. The
write to the site name is refused with exception 02, as for an address with no point at all: see [client
writes](../config/behaviours/client-writes.md) and [Modbus exceptions](../modbus/exceptions.md). The client
calls are those of the [C client](../library/library-client.md) and the [Python
client](../python/python-client.md).

### Check that the server answers

`elk --health station.scm` sends one real Modbus request (function code 08, echo) to the first device
and exits with status 0 when it answers. It works against the Scheme / Bash server and against the C and
Python programs, since all of them serve port 1502:

```bash
./elk --health station.scm; echo $?       # 0 while a server is running
```

The Python script above ends with the same check as a function, \ref elk::core::probe "probe()". In C,
@ref elk_modbus_probe "elk_modbus_probe()" is the same check, but it waits for the answer, so the thread that
steps the server must not call it: use `elk --health`, or call it from another process or thread. See
[Health check](../deployment/health-check.md).

## MQTT

The data logger of our team reads from an MQTT broker. The device of step 1 needs no Modbus for that: its
points get an MQTT topic and the device a topic prefix, and elk gets one connection. Because elk is the one who
connects to the broker, the broker is a `remote` here (to be the broker itself, see [Serve a device over MQTT](../mqtt-serve.md)):

```scheme
(remote "broker" (mqtt) (port 1883))

(device "pump-station"
  (id (mqtt "/pump-station"))
  (point "tank-level" (id (mqtt "/level")) (type float32) (static 2.5) (unit "m"))
  (point "pump-running" (id (mqtt "/pump-running")) (type bool)))
```

The remote names no `address`, so it is `127.0.0.1`: we expect the broker on this computer. Write `(address "192.168.1.20")` when it runs elsewhere.

This small config keeps two points of the station. Each has an MQTT topic. A
client subscribed to the broker sees the values at `127.0.0.1:1883/pump-station/level` and
`127.0.0.1:1883/pump-station/pump-running`, and a new value arrives whenever a point changes. Points without an
`(mqtt ...)` id are not published. The details, and what to do when nothing arrives, are in
[Publish a device to MQTT](../mqtt-publish.md); the C and Python calls are in
[remotes in C](../library/library-remotes.md#an-mqtt-broker-is-a-remote-too) and
[in Python](../python/python-remotes.md#an-mqtt-broker-is-a-remote-too).

## Next

The station now answers clients, over Modbus TCP, to an MQTT broker, or both, but every value still stands still. In the next step you make it move.

- [Step 3: Make it behave](tutorial-simulate.md)
