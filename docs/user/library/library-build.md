# Building from options

In this chapter we create a whole context from one value, an `elk_options_t`, instead of a sequence of `elk_add_device()`, `elk_device_add_point()` and `elk_add_endpoint()` calls. The options are plain data, so they can be `static const`, and the build copies what it keeps.

Let's start with a complete program. It describes one device with one point and a delay fault, serves it on port 1502 and runs until you stop it:

```c
#include <elk.h>
#include <stdio.h>

static const elk_point_t points[] = {
    {
        .name = "temperature",
        .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), ELK_MQTT("/temperature") },
        .type = ELK_TYPE_F32,
        .value.as_f32 = 21.5,
    },
};

static const char* const endpoint_ids[] = { "plc" };

static const elk_fault_t faults[] = {
    { .kind = ELK_FAULT_DELAY, .percent = 10, .delay_ms = 250 },
};

int main(void)
{
    elk_endpoint_options_t endpoint = { 0 };
    const elk_device_options_t devices[] = {
        {
            .name = "boiler",
            .ids = { ELK_MODBUS_UNIT(1), ELK_MQTT("/boiler") },
            .points = points,
            .point_count = 1,
            .endpoints = endpoint_ids,
            .endpoint_count = 1,
            .faults = faults,
            .fault_count = 1,
        },
    };
    elk_t* ctx = NULL;
    elk_result_t result;

    endpoint.name = "plc";
    endpoint.port = 1502;
    const elk_options_t options = {
        .devices = devices,
        .device_count = 1,
        .endpoints = &endpoint,
        .endpoint_count = 1,
    };

    result = elk_build(&options, &ctx);
    if (result != ELK_OK) {
        fprintf(stderr, "build: %s\n", elk_last_error(NULL));
        return 1;
    }
    result = (elk_result_t)elk_run(ctx);
    elk_destroy(ctx);
    return result == ELK_OK ? 0 : 1;
}
```

Build it as [Embedding elk in C](library-start.md#build-and-link) shows, run it, and read the point from another terminal:

```bash
./tools/modbus_probe.py holding 0 2 --as float32
```

```text
[21.5]
```

The program has three parts. The point and the fault are static data; the device options tie them to the endpoint name `"plc"`; and `elk_build()` turns the whole description into a running context, or fails with a message in `elk_last_error(NULL)`. The rest of this page goes through what the description can hold.

## The call

```c
elk_result_t elk_build(const elk_options_t* options, elk_t** out);
```

The context is first (`&ctx`), as in every constructor of the C API. The arrays in the options are read during the call and not kept.

## What the options hold

```c
struct elk_options_t
{
    const elk_device_options_t*     devices;
    uint32_t                        device_count;
    const elk_endpoint_options_t*   endpoints;
    uint32_t                        endpoint_count;
    const elk_remote_options_t*        remotes;
    uint32_t                        remote_count;
    uint32_t                        tui_ms;
    bool                            check_only;
};
```

With `check_only` set, the build checks each endpoint as @ref elk_endpoint_check "elk_endpoint_check()" does and creates none, so no port, serial device or PTY is opened and a port in use still passes. The context holds the devices and remotes. A tool that validates a config (the CLI's `--check` does) builds with it. Python: `BuildDesc.check_only`.

A device holds its protocol ids, its points, the ids of the endpoints that serve it, its device faults and a `modbus` part for everything that is Modbus only:

```c
struct elk_device_options_t
{
    const char*             name;
    elk_id_t                ids[ELK_PROTOCOL_COUNT];
    const elk_point_t*      points;
    uint32_t                point_count;
    const char* const*      endpoints;
    uint32_t                endpoint_count;
    const elk_fault_t*      faults;     /* device faults, copied in order */
    uint32_t                fault_count;
    const elk_function_t*   functions;          /* functions with a callback */
    uint32_t                function_count;
    const elk_custom_fault_t* custom_faults;    /* custom faults, copied in order */
    uint32_t                custom_fault_count;
    elk_modbus_device_options_t modbus;         /* the Modbus-only parts, below */
};

struct elk_modbus_device_options_t              /* include/elk_protocols/modbus.h */
{
    bool                        any_unit;
    elk_modbus_gateway_t        gateway;        /* { remote, unit }: forward every request to that remote; remote NULL = none; unit 0 = the request's */
    const elk_modbus_file_record_t*    file_records;       /* FC 20 and 21 */
    uint32_t                    file_record_count;
    const elk_modbus_fifo_t*           fifos;              /* FC 24 */
    uint32_t                    fifo_count;
    const elk_modbus_canopen_object_t* canopen_objects;    /* FC 43 / 13 */
    uint32_t                    canopen_object_count;
    const elk_modbus_id_object_t*      device_id_objects;         /* FC 43 / 14 */
    uint32_t                    device_id_object_count;
    const uint8_t*              server_id_additional_data;     /* FC 17 additional data */
    uint32_t                    server_id_additional_data_size;
    const uint8_t*              com_event_log;        /* FC 12 event bytes */
    uint32_t                    com_event_log_count;
    uint8_t                     server_id;          /* FC 17 */
    bool                        has_run_indicator;  /* false = 255 (run) */
    uint8_t                     run_indicator;
    uint8_t                     exception_status;   /* FC 07 */
    uint16_t                    com_status;         /* FC 11 and 12: 0 or 65535 */
};
```

The fields of `modbus` are the data forms of a config: the unit and the gateway, `(file ...)`, `(fifo ...)`, `(canopen-object ...)`, the [identification](../config/device/identification.md) strings and `(device-id-object ...)`, and the status bytes. The RTU timing of an endpoint (`frame_gap_ms`, `strict_t15`, `broadcast_execute`, `char_timing`) is likewise in the `modbus` part of `elk_endpoint_options_t`.

An identification object is `{ id, value }`. The id is an `elk_modbus_id_object_kind_t` such as `ELK_MODBUS_ID_VENDOR_NAME`, or 128-255 for an extended object. Listing an id twice fails, as does anything the matching `elk_device_add_*` call rejects (`devices[boiler].fifos[1]: ...`).

### Endpoints

An endpoint entry is an `elk_endpoint_options_t`, the same options `elk_add_endpoint()` takes. We start from a zeroed struct, which is the config defaults (TCP on `127.0.0.1:1502`, 8N1, TLS clients verified). Then we set `id`, the transport and its fields; `any_port` asks the OS for a free port.

The fields can also be listed in the initializer itself, as in `(elk_endpoint_options_t){ .name = "plc", .port = 1502 }`.

Listing a field that has a default re-initializes it, and clang and gcc report that under `-Wextra` (`-Winitializer-overrides` and `-Woverride-init`). A file that does it adds `#pragma GCC diagnostic ignored "-Woverride-init"`, as vlib's arena tests do for `ARENA_ALLOC` overrides.

The `faults` field carries the endpoint faults, which `elk_add_endpoint()` sets once the endpoint runs: the delay, drop, disconnect, corrupt-pdu and restart kinds, in the order of the `faults` array (`fault_count` entries). A fault that does not apply closes the endpoint and fails the call with its position, such as `faults[0]`.

### Remotes

A remote is a real PLC the context is the master of. It is the same connection `elk_add_remote()` declares:

```c
struct elk_remote_options_t
{
    const char*             name;       /* 1 to 31 letters, digits, '.', '-' or '_'; unique */
    elk_client_options_t    options;    /* client settings, as for elk_add_remote() */
    elk_id_t                device;     /* where calls that do not name one go: ELK_MODBUS_UNIT(n) for a Modbus remote */
};
```

We start `options` from a zeroed `elk_client_options_t` (or list the fields in the initializer), and set the transport and its fields. Network transports need an IP literal as address.

Remotes are declared before the endpoints and connect lazily, so a build never waits for a PLC.

### Functions, custom faults and gateways

- A function is `{ name, id, fn, user }`, the callback form of `(function ...)`. It is registered with `elk_device_add_function()`, so a failure names `devices[boiler].functions[0]`.
- A custom fault is an `elk_custom_fault_t` from a zeroed struct with a name and a handler. It is set with `elk_set_custom_fault()`, and a failure names `devices[boiler].custom_faults[0]`.
- A device with a `modbus.gateway.remote` forwards every request to that remote (`(gateway "REMOTE")` in a config). It takes no points, exactly as `elk_modbus_device_set_gateway()` requires. A failure names `devices[gw].gateway`.

### Build order

The build runs in this order:

1. devices;
2. points;
3. function codes;
4. custom faults;
5. `any_unit`;
6. endpoint bindings;
7. remotes;
8. gateways;
9. endpoints, each with its faults, applied as `elk_add_endpoint()` does;
10. device faults, so a fault is checked against the transports that will carry it.

Options with no endpoints build a device-only context, exactly as a config without `(endpoint ...)` does.

### What a build rejects

A build rejects what a config rejects:

- a device endpoint name that names no endpoint of the description (that device would be served by nothing);
- a unit id of 0 or 248-255 on an RTU or ASCII endpoint;
- a device with no `ELK_PROTOCOL_MODBUS` id (no unit id) assigned to an endpoint;
- two devices of one endpoint with the same unit id, or both with `any_unit` (devices of separate endpoints may each have it);
- two custom faults of one device with the same name;
- two points of one device with the same name or MQTT topic, a point name that is not 1 to 63 lowercase letters, digits or `-`, and a point with an MQTT topic on a device without a prefix;
- two serial endpoints on one serial device path.

## From a config

@ref elk_load_config "elk_load_config()" fills an `elk_options_t` from a config, so a config and a program describe a context the same way: we edit what it returned, and build it.

```c
elk_t* reader = NULL;
elk_options_t loaded;
elk_t* ctx = NULL;

if (elk_create(&reader) != ELK_OK ||
    elk_load_config(reader, ELK_CONFIG_FILE, "station.scm", &loaded) != ELK_OK) { ... }
elk_endpoint_options_t endpoint = loaded.endpoints[0];   /* edit a copy of the endpoint, then build with it */

endpoint.port = 1503;
loaded.endpoints = &endpoint;
loaded.endpoint_count = 1;
if (elk_build(&loaded, &ctx) != ELK_OK) { ... }
elk_destroy(reader);                    /* after the build: loaded lives in it */
```

The load only reads: nothing is added to `reader`. The build reports what only a build can see, such as a remote that cannot be opened. Python: `elk.load_config()` returns a `LoadedConfig`, a `BuildDesc` whose `endpoints` we may edit and whose `devices` take the devices we build in code, and `Context.build()` makes the context from it.

## Errors

A failed build destroys the half-built context, sets `*out` to NULL and leaves the reason in `elk_last_error(NULL)`.

The message names the entry as the description does: by its name when it has one, and by its index otherwise. A point is named by its `name`, not by its MQTT topic.

The result code is the one of the failing call. A remote that cannot be added reports `ELK_ERR_NOMEM` or `ELK_ERR_UNSUPPORTED` where that is the cause, and `ELK_ERR_INVALID` for a bad description. These are some messages:

```text
devices[boiler].points[temperature]: holding 0: address overlaps another point
endpoints[plc]: cannot listen on 127.0.0.1:1502 (address in use, invalid, or TLS setup failed)
endpoints[plc]: faults[0]: an endpoint fault is one of delay, drop, disconnect, corrupt-pdu or restart
remotes[grid]: unit 0 addresses no PLC
remotes[0].name is required
```

## Python

`Context.build()` takes the same description as Python objects:

```python
import elk

ctx = elk.Context.build(elk.BuildDesc(
    devices=[
        elk.BuildDevice(
            name="boiler",
            ids=1,
            points=[{"name": "temperature", "modbus": ("holding", 0), "value": 21.5}],
            endpoints=["plc"],
            faults={"delay": {"percent": 10, "delay_ms": 250}},
        ),
    ],
    remotes=[elk.BuildRemote("inverter", {"address": "192.0.2.10", "port": 502, "unit": 4})],
    endpoints=[elk.BuildEndpoint(
        elk.EndpointOptions(name="plc", port=1502),
        faults={"delay": {"percent": 5, "delay_ms": 100}},
    )],
))
```

Each point is a dictionary of `Device.add_point()` options, so ramps, models, callbacks and the other point features work as they do there.

The other entries work like this:

- A `BuildRemote` is a name plus the keyword arguments of `Context.add_remote()`. `Context.remotes` then lists it like one added directly.
- An endpoint entry is a `BuildEndpoint` with the same options as `Context.serve()` and its endpoint faults. A plain `EndpointOptions` or options dictionary still works.
- Endpoints are created but not started, as with `Context.serve()`. We drive them with `Context.serve_all()`, `Endpoint.step()` or `Endpoint.start()`. `Context.endpoints` returns the created `Endpoint` objects, so their faults can be changed later.
- A `BuildDevice` also takes the data fields: `file_records=[(file, record, values)]`, `fifos=[(address, values)]`, `canopen_objects=[(node, index, subindex, data)]`, `device_id_objects={elk.IdObject.VENDOR_NAME: "acme"}`, `server_id`, `run_indicator`, `server_id_additional_data`, `exception_status`, `com_status` and `com_event_log`.

On failure, `Context.build()` closes the half-built context and raises `ElkError`.

## Current scope

The description covers devices, points, device faults, endpoint bindings, endpoint options, endpoint faults, remotes, the terminal UI interval, the device data above, and the scripts below.

Every script of a config has a field as the text of its config form, so a config and a description say the same things:

- `machines` of a device: one `(machine ...)` form each, as in [machines](../config/machines/index.md).
- `point_actions` of a device: for a point, a trigger (`ELK_ACTION_ON_READ` or `ELK_ACTION_ON_WRITE`) and the body that follows `on-read` or `on-write` in a config (see [actions](../config/actions/index.md)), for example `(counter (step 5))` or `(set! self 1)`.
- `defined_actions` of the description: one `(define-action "NAME" ...)` form each. A point action of any device may name one.
- `cases` of a function (instead of `fn`): the `(on (modbus "HEX") ACTION)` forms of a config's `(function ...)`, for example `(on (modbus "01") (reply "00 2A"))`.
- `script` and `else_script` of a custom fault (instead of `fn`): the statements a config writes after `do` and `else`.

The text is read as data and never evaluated. Machines and point actions are compiled once the points, the remotes and the endpoints exist, so they may name any of them; a function and a custom fault are compiled when the device gets them, after its points and the remotes. A mistake fails the build, and the message names the device and the position inside the text, for example `devices[boiler]: line 1: ...`. A library built with `WITH_CONFIG=0` refuses these fields with `ELK_ERR_UNSUPPORTED`. A program can still get the same effects with the point callbacks (`on_read`, `on_write`) and the device hooks.

In Python these are `BuildDevice(machines=[...], point_actions=[(point, "read" or "write", body)])`, `BuildDesc(defined_actions=[...])`, `BuildFunction(name, modbus=CODE, cases="...")` and a custom-fault dictionary with `script` (and `else_script`). `Device.add_function(cases=...)` and `Device.set_custom_fault(script=...)` take the same text at run time.

@ref elk_add_device "elk_add_device()", @ref elk_device_add_function "elk_device_add_function()" and @ref elk_set_custom_fault "elk_set_custom_fault()" take the same fields at run time, with one difference for point actions: a point action there must be an inline body, because defined actions belong to the description.

## Where next

You can now describe a whole context as data. The next two chapters go through its parts: the devices and their points, then the endpoints that serve them.

- [Devices and points](library-device.md)
- [Endpoints](library-serve.md)
- [The C API reference](https://github.com/BolvicBolvicovic/elk/blob/main/include/elk.h)
