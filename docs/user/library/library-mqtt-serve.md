# Serving MQTT from C and Python

In this page we make an elk endpoint an MQTT broker for the points of our devices: a client subscribes to read them and publishes to a topic to write the point. It is the other side of [talking to a broker](library-mqtt-client.md), and the same device can be served over Modbus at the same time.

## Give the device a prefix and its points a topic

A broker serves the points that have an MQTT topic below a device that has a topic prefix, the `ELK_MQTT()` ids of the device and of its points (see [devices and points](library-device.md)). The topic a client uses is the prefix and the topic joined with one `/`, without the leading `/`: `boiler` and `temperature` make `boiler/temperature`. There is no `address:port` in front, because the broker is the root, unlike the topics that elk's own [publisher](library-remotes.md) writes to somebody else's broker.

```c
elk_add_device(ctx, &(elk_device_t){ .name = "boiler", .ids = { ELK_MODBUS_UNIT(1), ELK_MQTT("/boiler") } });

elk_point_t temperature = { .name = "temperature", .type = ELK_TYPE_F32, .kind = ELK_POINT_STATIC,
			    .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), ELK_MQTT("/temperature") },
			    .value = { .as_f32 = 21.5f } };
elk_point_t setpoint    = { .name = "setpoint", .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC,
			    .ids = { ELK_MQTT("/setpoint") }, .value = { .as_u16 = 7 } };
elk_device_add_point(ctx, "boiler", &temperature);
elk_device_add_point(ctx, "boiler", &setpoint);
```

```python
boiler = ctx.add_device(elk.ProtocolIds.device(1, "/boiler"), "boiler")
boiler.add_point("temperature", type="f32", value=21.5,
                 ids=elk.ProtocolIds.point("holding", 0, "/temperature"))   # Modbus and MQTT
boiler.add_point("setpoint", type="u16", value=7, mqtt="/setpoint")          # MQTT only
```

A point with a Modbus id and a topic is served by both protocols, and one with only a topic is an MQTT point. A device bound to a broker needs a prefix, and does not need a unit id: a device with a prefix and no `ELK_MODBUS_UNIT()` is served by a broker and by no Modbus endpoint. A point whose `access` is `write-only` or `private` is not published, and one that is `read-only` or `private` refuses the writes of MQTT clients (see [points](../config/points/point.md)).

## Create the endpoint

An endpoint with `ELK_FRAMING_MQTT` on a TCP link is a broker. It is created and stepped like [any endpoint](library-serve.md); the devices it serves are the ones that list its name with @ref elk_device_add_endpoint "elk_device_add_endpoint()".

```c
elk_endpoint_t broker = { .name = "broker", .framing = ELK_FRAMING_MQTT };
broker.link.tcp.address = "127.0.0.1";
broker.link.tcp.port    = 1883;            /* 0 is 1883, or 8883 with TLS */
broker.mqtt.username    = "operator";      /* optional: the login a client must give */
broker.mqtt.password    = "s3cret";

elk_device_add_endpoint(ctx, "boiler", "broker");
elk_add_endpoint(ctx, &broker);
```

```python
boiler.add_endpoint("broker")
broker = ctx.serve(name="broker", framing="mqtt", port=1883,
                   username="operator", password="s3cret").start()    # the login is optional
```

- `mqtt.username` and `mqtt.password` (1 to 127 bytes, a password needs a user name) are the login the broker asks for. Without them any client may connect. A client id or a retain flag in `mqtt` is `ELK_ERR_INVALID`, since they belong to a client, and so are the Modbus options.
- In Python the options are keyword arguments of `Context.serve()`: `framing="mqtt"` needs a TCP link (the default), `port` is yours to choose (`0` asks for a free loopback port), `username` and `password` are the login, and `tls_enabled=True` turns on TLS. `idle_timeout_ms`, `seed`, the `http_*` options and the TLS options work as for a Modbus endpoint; the Modbus options (`baud`, `frame_gap_ms`, `broadcast_execute`, ...) are refused with `ElkError`. `Endpoint` and `Context.running_endpoints` report the options back, `username` and `password` included.
- `link.tcp.tls` works as for a Modbus endpoint: a certificate, a key and optionally client certificates, the default port is then 8883.
- `idle_timeout_ms`, `seed`, the HTTP endpoint and the endpoint [faults](library-endpoint-faults.md) apply as well. A fault of the endpoint acts on every MQTT packet, the way it acts on every Modbus reply.
- @ref elk_endpoint_restart "elk_endpoint_restart()", @ref elk_health "elk_health()" and the state hook report on it like on any endpoint.

## What a client sees

- **Reading.** A client that subscribes gets the current value of every matching point at once, with the retain flag set, and then every change without it. The filters `+` and `#` work; a filter that starts with `$` is not matched by `#`. A client that only wants one value uses @ref elk_client_read "elk_client_read()", which is exactly that subscription (see [the MQTT client](library-mqtt-client.md)).
- **Writing.** A PUBLISH to the topic of a point writes it as a Modbus client would write the same value: the payload is text of the point's type (`true`, `false`, `1`, `0`, decimal digits, a number, or the text), a read-only point, a point that a machine drives and a value outside the point's range are refused, a point written by a client turns static. The access hook of the device may veto, and the written hook and the on-write actions and callbacks run: they see an @ref elk_access_t "elk_access_t" with `protocol` `ELK_PROTOCOL_MQTT`, in Python `Access.protocol` is `AccessProtocol.MQTT` (see [hooks](library-hooks.md)). MQTT 3.1.1 cannot say no to a publish, so a refused write is acknowledged like any other (PUBACK at QoS 1; PUBREC and PUBCOMP at QoS 2) and counted in [`elk_mqtt_writes_total`](../observability/metrics/metrics.md). A topic that is no point is relayed to the clients whose filters match it, at QoS 0. With the retain flag such a message is kept (32 topics) and sent to later subscribers; an empty payload forgets the topic. The retain flag of a publish at a point does nothing.
- **Device faults** act on a broker as on Modbus: `error`, `drop` and `sensor-disconnect` suppress a publish, `corrupt` flips its last byte, `delay` holds it (later changes of the same point wait behind it and the client gets the latest value), and `restart` restarts the device after it. On a write the fault decides the acknowledgement: `delay` holds it, `error` and `drop` suppress it, and the write is applied in every case.
- **Status topics.** The broker publishes its own `$SYS/broker/...` topics, listed in the [endpoint reference](../config/endpoint/mqtt.md).
- **WebSocket.** `mqtt.websocket` (Python `websocket=True`) also takes MQTT over WebSocket on the same port, as the [config key](../config/endpoint/mqtt.md) `websocket` does.
- **Sessions.** A client that connects with CleanSession=0 and a client id keeps its session while it is away (up to 16, in memory: see [the endpoint reference](../config/endpoint/mqtt.md)), and a client id that connects again closes the older connection. A last will is published when a connection ends without DISCONNECT, and a subscriber gets the QoS it asked for, 0, 1 or 2 (see [the endpoint reference](../config/endpoint/mqtt.md)).

## A complete example in Python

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

## Limits

A broker serves up to 32 clients and 4096 published points, a packet from a client is at most 1 KiB, a client keeps at most 16 topic filters, and a value it publishes is at most 256 bytes of text. Nothing allocates while it serves.

## One device over Modbus and MQTT

```c
elk_device_add_endpoint(ctx, "boiler", "modbus");
elk_device_add_endpoint(ctx, "boiler", "broker");
```

```python
boiler.add_endpoint("modbus")
boiler.add_endpoint("broker")
```

Both endpoints share the tables of the device and the lock of the context, so a Modbus write is published to the subscribers of the topic and an MQTT write is read back over Modbus. A point that exists only for MQTT is invisible to Modbus clients, and a Modbus-only point is invisible to MQTT clients.

## Where next

- [Talking to an MQTT broker](library-mqtt-client.md) is the client side, which is what tests a broker like this one.
- [Metrics](../observability/metrics/metrics.md) lists the `elk_mqtt_` series of a broker endpoint.
