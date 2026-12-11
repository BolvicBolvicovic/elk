# Building from options

`elk_build()` creates a whole context from one `elk_options_t` instead of a sequence of
`elk_add_device()`, `elk_device_add_point()` and `elk_endpoint_create()` calls. The options are
plain data, so they can be `static const`; the build copies what it keeps.

```c
elk_result_t elk_build(elk_t** out, const elk_options_t* options);
```

The context is first (`&ctx`), as in every constructor of the C API. The arrays in the options are
read during the call and not kept.

## Options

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
};
```

A device holds its protocol ids, its points, the ids of the endpoints that serve it, its device
faults and `any_unit`:

```c
struct elk_device_options_t
{
    const char*             name;
    elk_protocol_ids_t      id;
    const elk_point_t*      points;
    uint32_t                point_count;
    const char* const*      endpoints;
    uint32_t                endpoint_count;
    const elk_fault_t* const* faults;   /* indexed by elk_fault_kind_t; NULL = none */
    bool                    any_unit;
    const char*             gateway;    /* remote to forward every request to; NULL = none */
    uint8_t                 gateway_unit;   /* unit id sent to that remote; 0 = the request's */
    const elk_function_code_t* function_codes;  /* user-defined function codes */
    uint32_t                function_code_count;
    const elk_custom_fault_t* custom_faults;    /* custom faults, copied in order */
    uint32_t                custom_fault_count;
    const elk_file_record_t*    file_records;       /* FC 20 and 21 */
    uint32_t                    file_record_count;
    const elk_fifo_t*           fifos;              /* FC 24 */
    uint32_t                    fifo_count;
    const elk_canopen_object_t* canopen_objects;    /* FC 43 / 13 */
    uint32_t                    canopen_object_count;
    const elk_id_object_t*      device_id_objects;         /* FC 43 / 14 */
    uint32_t                    device_id_object_count;
    const uint8_t*              server_id_additional_data;     /* FC 17 additional data */
    uint32_t                    server_id_additional_data_len;
    const uint8_t*              com_event_log;        /* FC 12 event bytes */
    uint32_t                    com_event_log_count;
    uint8_t                     server_id;          /* FC 17 */
    bool                        has_run_indicator;  /* false = 255 (run) */
    uint8_t                     run_indicator;
    uint8_t                     exception_status;   /* FC 07 */
    uint16_t                    com_status;         /* FC 11 and 12: 0 or 65535 */
};
```

The fields after `custom_fault_count` are the data forms of a config: `(file ...)`, `(fifo ...)`,
`(canopen-object ...)`, the [identification](../config/device/identification.md) strings and
`(device-id-object ...)`, and the status bytes. An identification object is `{ id, value }`: an
`elk_id_object_kind_t` such as `ELK_ID_VENDOR_NAME`, or 128-255 for an extended object. Listing an
id twice fails, as does anything the matching `elk_device_add_*` call rejects
(`devices[boiler].fifos[1]: ...`).

An endpoint entry is `elk_endpoint_options_t`, the same options `elk_endpoint_create()` takes.
Use `ELK_ENDPOINT_OPTIONS_INIT(...)` (or `elk_endpoint_options_defaults()` in non-static options)
to start from the config defaults, then set `id`, the transport and its fields; the fields can also
be listed in the initializer itself, `ELK_ENDPOINT_OPTIONS_INIT(.id = "plc", .port = 1502)`, and
calling it with no field gives the defaults. Listing a field that has a default re-initializes it,
which clang and gcc report under `-Wextra` (`-Winitializer-overrides` and `-Woverride-init`); a
file that does it adds `#pragma GCC diagnostic ignored "-Woverride-init"`, as vlib's arena tests
do for `ARENA_ALLOC` overrides. Its `faults` field carries the endpoint faults, which
`elk_endpoint_create()` sets once the endpoint runs (the delay, drop, disconnect, corrupt and
restart kinds, indexed by `elk_fault_kind_t`); a fault that does not apply closes the endpoint and
fails the call with `faults[error]`.

A remote is a real PLC the context is the master of, the same connection
`elk_context_add_remote()` declares:

```c
struct elk_remote_options_t
{
    const char*             name;       /* 1 to 31 letters, digits, '.', '-' or '_'; unique */
    elk_client_options_t    options;    /* client settings, as for elk_context_add_remote() */
    uint8_t                 unit_id;    /* unit id of calls that do not name one */
};
```

Start `options` from `ELK_CLIENT_OPTIONS_INIT(...)` (or `elk_client_options_defaults()`), listing
the fields to change as for the endpoint initializer, or set them afterwards; network transports
need an IP literal as address. Remotes are declared before the endpoints and connect lazily, so a
build never waits for a PLC.

A user-defined function code is `{ code, fn, user }`, the callback form of `(function-code ...)`;
it is registered with `elk_device_add_function_code()`, so a failure names
`devices[boiler].function_codes[0]`. A custom fault is an `elk_custom_fault_t` from
`elk_custom_fault_defaults()` with a name and a handler, set with
`elk_device_set_custom_fault()`; a failure names `devices[boiler].custom_faults[0]`.

A device with a `gateway` forwards every request to that remote (`(gateway "REMOTE")` in a config)
and takes no points, exactly as `elk_device_set_gateway()` requires; a failure names
`devices[gw].gateway`.

The build order is devices, points, function codes, custom faults, `any_unit`, endpoint bindings,
remotes, gateways, endpoints
(each with its faults, applied as `elk_endpoint_create()` does), then device faults (so a fault is
checked against the transports that will carry it).
Options with no endpoints build a device-only context, exactly as a config without
`(endpoint ...)` does.

A build rejects what a config rejects:
- a device endpoint id that names no endpoint of the description (that device would be served
  by nothing);
- a unit id of 0 or 248-255 on an RTU or ASCII endpoint (a zeroed device is unit 0);
- two devices of one endpoint with the same unit id, or both with `any_unit` (devices of separate
  endpoints may each have it);
- two custom faults of one device with the same name;
- two points of one device with the same name or MQTT topic, a point name that is not 1 to 63
  lowercase letters, digits or `-`, and a point with an MQTT topic on a device without a prefix;
- two serial endpoints on one serial device path.

## Errors

A failed build destroys the half-built context, sets `*out` to NULL and leaves the reason in
`elk_last_error(NULL)`. The message names the entry as the description does, by its name when it
has one and by its index otherwise (a point by its `name`; its MQTT topic is not its name). The result
code is the one of the failing call: a remote that cannot be added reports `ELK_ERR_NOMEM` or
`ELK_ERR_UNSUPPORTED` where that is the cause, `ELK_ERR_INVALID` for a bad description:

```text
devices[boiler].points[temperature]: holding 0: address overlaps another point
endpoints[plc]: cannot listen on 127.0.0.1:1502 (address in use, invalid, or TLS setup failed)
endpoints[plc]: faults[error]: an endpoint fault is one of delay, drop, disconnect, corrupt or restart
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
            points=[{"name": "temperature", "modbus": ("holding", 0), "value": 21.5,
                     "readable": True}],
            endpoints=["plc"],
            faults={"delay": {"percent": 10, "delay_ms": 250}},
        ),
    ],
    remotes=[elk.BuildRemote("inverter", {"address": "192.0.2.10", "port": 502, "unit": 4})],
    endpoints=[elk.BuildEndpoint(
        elk.EndpointOptions(id="plc", port=1502),
        faults={"delay": {"percent": 5, "delay_ms": 100}},
    )],
))
```

Each point is a dictionary of `Device.add_point()` options, so ramps, models, callbacks and the
other point features work as they do there. A `BuildRemote` is a name plus the keyword arguments
of `Context.add_remote()`; `Context.remotes` then lists it like one added directly. An endpoint
entry is a `BuildEndpoint` with the same options as `Context.serve()` and its endpoint faults; a
plain `EndpointOptions` or options dictionary still works. Endpoints are created but not started,
as with `Context.serve()`: drive them with `Context.serve_all()`, `Endpoint.step()` or
`Endpoint.start()`; `Context.endpoints` returns the created `Endpoint` objects, so their faults
can be changed later. A `BuildDevice` also takes the data fields: `file_records=[(file, record,
values)]`, `fifos=[(address, values)]`, `canopen_objects=[(node, index, subindex, data)]`,
`device_id_objects={elk.IdObject.VENDOR_NAME: "acme"}`, `server_id`, `run_indicator`, `server_id_additional_data`,
`exception_status`, `com_status` and `com_event_log`. On failure `Context.build()` closes the half-built context and raises
`ElkError`.

## Current scope

This is the first slice of the declarative path. It covers devices, points, device faults, endpoint
bindings, endpoint options, endpoint faults and remotes, including the terminal UI interval, and
the device data above. Compared with a config, these are still missing from the options: machines,
point actions and links. Add them with the existing imperative calls after
`elk_build()` returns, exactly as a program that builds its devices by hand does.

## Example

```c
#include <elk.h>
#include <stdio.h>

static const elk_point_t points[] = {
    {
        .name = "temperature",
        .id = { .modbus = { ELK_HOLDING, 0 }, .mqtt = "/temperature" },
        .type = ELK_TYPE_F32,
        .value = 21.5,
        .readable = true,
    },
};

static const char* const endpoint_ids[] = { "plc" };

static const elk_fault_t delay = { .percent = 10, .delay_ms = 250 };
static const elk_fault_t* const faults[ELK_FAULT_KIND_COUNT] = {
    [ELK_FAULT_DELAY] = &delay,
};

int main(void)
{
    elk_endpoint_options_t endpoint = ELK_ENDPOINT_OPTIONS_INIT();
    const elk_device_options_t devices[] = {
        {
            .name = "boiler",
            .id = { .modbus = { .address = 1 }, .mqtt = "/boiler" },
            .points = points,
            .point_count = 1,
            .endpoints = endpoint_ids,
            .endpoint_count = 1,
            .faults = faults,
        },
    };
    elk_t* ctx = NULL;
    elk_result_t result;

    endpoint.id = "plc";
    endpoint.port = 1502;
    const elk_options_t options = {
        .devices = devices,
        .device_count = 1,
        .endpoints = &endpoint,
        .endpoint_count = 1,
    };

    result = elk_build(&ctx, &options);
    if (result != ELK_OK) {
        fprintf(stderr, "build: %s\n", elk_last_error(NULL));
        return 1;
    }
    result = (elk_result_t)elk_run(ctx);
    elk_destroy(ctx);
    return result == ELK_OK ? 0 : 1;
}
```

## See also

- [Devices and points](library-device.md)
- [Endpoints](library-serve.md)
- [The C API reference](https://github.com/BolvicBolvicovic/elk/blob/main/include/elk.h)
