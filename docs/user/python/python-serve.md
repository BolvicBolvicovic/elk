# Serving from Python

Pick a transport, create the endpoint, start it on a background thread and read the station with a client, the way your own code will.

An endpoint has an id and exposes, over one transport, the devices of its context that list that id with \ref elk::core::Device::add_endpoint "Device.add_endpoint()" (in a config, `(endpoints ...)`) at the moment it is created; \ref elk::core::Device::remove_endpoint "Device.remove_endpoint()" drops an assignment (refused while an open endpoint serves the device), \ref elk::core::Device::endpoints "Device.endpoints" lists them and \ref elk::core::Endpoint::devices "Endpoint.devices" lists the devices an endpoint serves. A device that lists no endpoint is only simulated, and devices added later are not served, so build the devices first, as in [step 1](python-device.md). A context holds up to 8 endpoints.

## Options

\ref elk::core::EndpointOptions "EndpointOptions" holds the settings of a transport; the defaults are
those of a config file (TCP on `127.0.0.1:1502`, loopback only). The example asks for port 0, so the OS
picks a free port (tests can run in parallel, and nobody can take the port between the choice and the bind);
\ref elk::core::Endpoint::port "Endpoint.port" reads the port the endpoint got (and
\ref elk::core::Endpoint::http_port "Endpoint.http_port" the HTTP one). The example also turns on the HTTP endpoint that [runtime control](python-lifetimes.md#runtime-control) uses.
\ref elk::core::Context::check_endpoint "Context.check_endpoint()" validates the options without
starting anything, \ref elk::core::Context::serve "Context.serve()" creates the endpoint (`ctx` is
the context, `dev` its device, assigned to the endpoint `"ep"`) and \ref elk::core::Endpoint::start "Endpoint.start()" runs it on a background
thread, so your program keeps control of the process:

```python
dev.add_endpoint("ep")
options = elk.EndpointOptions(port=0, id="ep", http_address="127.0.0.1", http_port=0, http_control=True)
ctx.check_endpoint(options)
endpoint = ctx.serve(options).start()
options.port, options.http_port = endpoint.port, endpoint.http_port
print("alive:", elk.probe(options, 1, 1000))
```

\ref elk::core::probe "probe()" is the client side of `elk --health`: one echo request to unit 1
of the endpoint described by `options`, with a timeout of 1000 ms, true when the server answers. It is how
a test waits for an endpoint to be ready:

```text
alive: True
```

## Transports

One context can run several endpoints over the same devices, in any transport: TCP, UDP, RTU, ASCII and
their over-TCP and over-UDP variants, and PTY or serial ports for RTU and ASCII (an endpoint for a PTY,
`transport="rtu-pty"`, exposes `Endpoint.pty_name` for a serial client to open). Options can also come from a
config: \ref elk::core::Context::config_endpoint_options "Context.config_endpoint_options()" returns the
`(endpoint ...)` section of a file loaded with `Context.load_config()` as `EndpointOptions` (or `None`),
\ref elk::core::Context::serve_config "Context.serve_config()" serves exactly that, and
`check_endpoint()` validates changes first. \ref elk::core::Context::running_endpoints "Context.running_endpoints"
lists the options of every running endpoint of the context, and \ref elk::core::Context::endpoints "Context.endpoints"
returns the `Endpoint` objects themselves, including ones that are created but not started (for example by
`Context.build()`). The example loads a profile into a second context,
checks the same options in four transports (the keyword arguments of `check_endpoint` override fields of
the options), serves one of them under the profile's endpoint id, which its device lists, and probes it:

```python
with elk.Context() as ctx2:
    ctx2.load_config(str(ROOT / "profiles" / "flow-meter.scm"))
    wanted = ctx2.config_endpoint_options()
    print(f"the profile asks for {wanted.transport.name.lower()} on port {wanted.port}")
    for transport in ("tcp", "udp", "rtu-tcp", "ascii-tcp"):
        ctx2.check_endpoint(wanted, transport=transport, port=0)
    rtu = elk.EndpointOptions(transport="rtu-tcp", port=0, id=wanted.id)
    with ctx2.serve(rtu).start() as rtu_endpoint:
        rtu.port = rtu_endpoint.port
        print("rtu-tcp endpoint probe:", elk.probe(rtu, 1, 1000))
    print("RTU timing at 19200 baud:", elk.rtu_timing(19200))
```

```text
the profile asks for tcp on port 1502
rtu-tcp endpoint probe: True
RTU timing at 19200 baud: RtuTiming(t35_us=2006, gap_ms=3)
```

\ref elk::core::rtu_timing "rtu_timing()" tells the t3.5 and inter-frame gap a serial endpoint would
use at a baud rate. Machines and faults are written in config files.

### RS-485

A serial endpoint (`transport="rtu-device"` or `"ascii-device"`) switches an RS-485 transceiver through
`rs485=Rs485Options(...)`: `"kernel"` lets the driver toggle RTS, `"rts"` makes elk toggle it itself
(assert, `rts_delay_before_us`, send, wait for the last bit, `rts_delay_after_us`, release; exact
delays, no new request meanwhile). With `"rts"`, `set_rts` replaces the RTS line:

```python
def direction(transmit: bool) -> None:
    gpio.write(17, transmit)   # True: enable the transmitter

opts = elk.EndpointOptions(transport="rtu-device", path="/dev/ttyAMA0", baud=19200,
                            rs485=elk.Rs485Options("rts", rts_delay_after_us=300, set_rts=direction))
```

It is called with `False` when the port opens and with `True` and `False` around every reply, on the
thread that steps the endpoint and with the context lock held: it must return quickly and must not call
the same \ref elk::core::Context "Context". An exception it raises is printed. The `Endpoint` (or
`Client`, or the context for a remote) keeps the callback alive. See
[RS-485](../transports/transport-rtu.md#rs-485).

## See also

- [Serving from C](../library/library-serve.md)
- [Tutorial step 2: Serve it and read it](../tutorial/tutorial-serve.md)
- [Health, readiness and metrics endpoint](../observability/http-endpoint.md)
- \ref core.py "Python API reference"
