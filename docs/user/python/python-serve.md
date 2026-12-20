# Serving from Python

In this chapter we pick a transport, create an endpoint, start it on a background thread and read the station with a client, the way our own code will.

An endpoint has an id and exposes, over one transport, the devices of its context that list that id. We make a device list it with \ref elk::core::Device::add_endpoint "Device.add_endpoint()" (in a config, `(endpoints ...)`), before the endpoint is created.

Three more calls inspect and undo assignments:

- \ref elk::core::Device::remove_endpoint "Device.remove_endpoint()" drops an assignment. It is refused while an open endpoint serves the device.
- \ref elk::core::Device::endpoints "Device.endpoints" lists the endpoints of a device.
- \ref elk::core::Endpoint::devices "Endpoint.devices" lists the devices an endpoint serves.

A device that lists no endpoint is only simulated. Devices added after the endpoint is created are not served, so we build the devices first, as in [step 1](python-device.md). A context holds up to 8 endpoints.

## Options

\ref elk::core::EndpointOptions "EndpointOptions" holds the settings of a transport. The defaults are those of a config file: TCP on `127.0.0.1:1502`, loopback only.

The example asks for port 0, so the OS picks a free port. Tests can then run in parallel, and nobody can take the port between the choice and the bind. \ref elk::core::Endpoint::port "Endpoint.port" reads the port the endpoint got, and \ref elk::core::Endpoint::http_port "Endpoint.http_port" the HTTP one. The example also turns on the HTTP endpoint that [runtime control](python-lifetimes.md#runtime-control) uses.

Three calls take us from options to a running endpoint. In the example, `ctx` is the context and `dev` its device, assigned to the endpoint `"ep"`:

- \ref elk::core::Context::check_endpoint "Context.check_endpoint()" validates the options without starting anything.
- \ref elk::core::Context::serve "Context.serve()" creates the endpoint.
- \ref elk::core::Endpoint::start "Endpoint.start()" runs it on a background thread, so our program keeps control of the process.

```python
dev.add_endpoint("ep")
options = elk.EndpointOptions(port=0, name="ep", http_address="127.0.0.1", http_port=0, http_control=True)
ctx.check_endpoint(options)
endpoint = ctx.serve(options).start()
options.port, options.http_port = endpoint.port, endpoint.http_port
print("alive:", elk.probe(options, 1, 1000))
```

\ref elk::core::probe "probe()" is the client side of `elk --health`: one echo request to unit 1 of the endpoint described by `options`, with a timeout of 1000 ms. It is true when the server answers. It is how a test waits for an endpoint to be ready:

```text
alive: True
```

## Transports

One context can run several endpoints over the same devices, in any transport: TCP, UDP, RTU, ASCII and their over-TCP and over-UDP variants, and PTY or serial ports for RTU and ASCII. An endpoint for a PTY (`transport="rtu-pty"`) exposes `Endpoint.pty_name` for a serial client to open.

Options can also come from a config:

- \ref elk::core::load_config "load_config()" reads a file and returns a `LoadedConfig`, a `BuildDesc` whose `endpoints` are the `(endpoint ...)` sections as `BuildEndpoint` (their `options` are `EndpointOptions`, their `faults` the endpoint faults); the list is empty when the file has none.
- \ref elk::core::Context::build "Context.build()" makes the context from it, endpoints included; \ref elk::core::Context::serve "Context.serve()" serves one of them on a context that has none yet, faults included, and `check_endpoint()` validates changes first.
- \ref elk::core::Context::running_endpoints "Context.running_endpoints" lists the options of every running endpoint of the context.
- \ref elk::core::Context::endpoints "Context.endpoints" returns the `Endpoint` objects themselves, including ones that are created but not started (for example by `Context.build()`).

The example reads a profile and builds a second context from it with `check_only`, which checks the endpoints of the file without opening them, then checks the same options in four transports. The keyword arguments of `check_endpoint` override fields of the options. It then serves one of them under the profile's endpoint name, which its device lists, and probes it:

```python
config = elk.load_config(str(ROOT / "profiles" / "flow-meter.scm"))
wanted = config.endpoints[0].options
print(f"the profile asks for {wanted.framing.name.lower()} on a {wanted.link.name.lower()} link, port {wanted.port}")
config.check_only = True      # check its endpoints, open none: the example opens its own below
with elk.Context.build(config) as ctx2:
    for other in (dict(), dict(link="udp"), dict(framing="rtu"), dict(framing="ascii")):
        ctx2.check_endpoint(wanted, port=0, **other)
    rtu = elk.EndpointOptions(framing="rtu", port=0, name=wanted.name)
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

\ref elk::core::rtu_timing "rtu_timing()" tells the t3.5 and inter-frame gap a serial endpoint would use at a baud rate. Machines and faults are written in config files.

### RS-485

A serial endpoint (`link="serial"` with `framing="rtu"` or `"ascii"`) switches an RS-485 transceiver through `rs485=Rs485Options(...)`. The mode is one of two:

- `"kernel"` lets the driver toggle RTS.
- `"rts"` makes elk toggle it itself: assert, wait `rts_delay_before_us`, send, wait for the last bit, wait `rts_delay_after_us`, release. The delays are exact, and no new request is handled meanwhile.

With `"rts"`, `set_rts` replaces the RTS line:

```python
def direction(transmit: bool) -> None:
    gpio.write(17, transmit)   # True: enable the transmitter

opts = elk.EndpointOptions(link="serial", framing="rtu", path="/dev/ttyAMA0", baud=19200,
                            rs485=elk.Rs485Options("rts", rts_delay_after_us=300, set_rts=direction))
```

It is called with `False` when the port opens, and with `True` and `False` around every reply. It runs on the thread that steps the endpoint, with the context lock held, so it must return quickly and must not call the same \ref elk::core::Context "Context". An exception it raises is printed.

The `Endpoint` (or `Client`, or the context for a remote) keeps the callback alive. See [RS-485](../transports/transport-rtu.md#rs-485).

## Where next

Once the station is served, you can probe it, move its values, and test against it. [Host writes](../library/library-simulate.md) is the next page. The C chapter has the same calls, and the tutorial step runs them in order.

- [Serving from C](../library/library-serve.md) has the same calls in C.
- [Tutorial step 2: Choose a protocol and serve it](../tutorial/tutorial-serve.md) serves the station over Modbus and MQTT.
- [Health, readiness and metrics endpoint](../observability/http-endpoint.md) describes the HTTP endpoint the example turned on.
- \ref core.py "Python API reference"
