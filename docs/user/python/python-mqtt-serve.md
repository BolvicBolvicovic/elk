# Serving MQTT from Python

In this page we make an endpoint an MQTT broker for the points of our devices: a client subscribes to read them and publishes to a topic to write the point. It is the other side of [talking to a broker](python-mqtt-client.md), and the same device can be served over Modbus at the same time. The rules (topics, retained values, writes, faults, limits) are those of [the C API](../library/library-mqtt-serve.md) and of [the config form](../config/endpoint/mqtt.md).

## A prefix, a topic, a broker

A broker serves the points that have an MQTT topic of a device that has a prefix. Give the device its prefix with `ProtocolIds.device()` (the unit id is optional for a device that only a broker serves), the points their topic with `mqtt=` or `ProtocolIds.point()`, and pass `framing="mqtt"` to `Context.serve()`. The topic a client uses is the prefix and the topic without the leading `/`: `boiler/temperature`.

```python
import socket

import elk

with socket.socket() as probe:               # a free port for the example
    probe.bind(("127.0.0.1", 0))
    port = probe.getsockname()[1]

with elk.Context() as ctx:
    boiler = ctx.add_device(elk.ProtocolIds.device(1, "/boiler"), "boiler")
    boiler.add_point("temperature", type="f32", value=21.5,
                     ids=elk.ProtocolIds.point("holding", 0, "/temperature"))   # Modbus and MQTT
    boiler.add_point("setpoint", type="u16", value=7, mqtt="/setpoint")          # MQTT only
    boiler.add_endpoint("broker")
    broker = ctx.serve(name="broker", framing="mqtt", port=port).start()

    with elk.Client(framing="mqtt", port=port, timeout_ms=3000) as client:
        print(client.read(mqtt="boiler/temperature", type="f32"))                # 21.5
        client.write(mqtt="boiler/setpoint", type="u16", value=9)                # a publish writes the point
    broker.stop()
```

The options that matter for a broker:

- `framing="mqtt"` needs a TCP link (the default). `port` is yours to choose, 1883 by convention (8883 with `tls_enabled=True`); `0` asks for a free loopback port, as for any endpoint.
- `username` and `password` (1 to 127 bytes, a password needs a user name) are the login a client must give; without them any client connects. They cross the network in clear text without TLS.
- `idle_timeout_ms`, `seed`, the `http_*` options and the TLS options work as for a Modbus endpoint, and the [endpoint faults](python-serve.md) act on every MQTT packet. The Modbus options (`baud`, `frame_gap_ms`, `broadcast_execute`, ...) are refused with `ElkError`.
- A device bound to a broker needs an MQTT prefix and no unit id. `Endpoint` and `Context.running_endpoints` report the options back, `username` and `password` included.

## What a client sees

A client that subscribes gets the current value of every matching point at once, with the retain flag set, and then every change. A publish writes the point as a Modbus client writing the same value would: a `read-only` or `private` point, one a machine drives and a value outside the range refuse it, and the access and written hooks and the on-write callbacks run. MQTT 3.1.1 cannot refuse a publish, so a refused write is acknowledged like any other and counted in the [`elk_mqtt_writes_total`](../observability/metrics/elk-mqtt-writes-total.md) metric. Hooks tell an MQTT write by `Access.protocol`, which is `AccessProtocol.MQTT` (see [hooks](python-hooks.md)).

## Where next

- [Talking to an MQTT broker from Python](python-mqtt-client.md) is the client side, which tests a broker like this one.
- [Serving from Python](python-serve.md) for the endpoint options every transport shares.
