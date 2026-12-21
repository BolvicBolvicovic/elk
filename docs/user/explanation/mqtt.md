# MQTT

elk speaks MQTT in two directions. It can publish its devices to a broker that you run, and it can be a broker itself for the points of its devices. This page explains how that fits with the rest of elk and what to expect; the exact keys are in the [MQTT remote reference](../config/remote/mqtt.md) and the [MQTT endpoint reference](../config/endpoint/mqtt.md).

## Two directions: a publisher and a broker

- **A publisher** is a [remote](endpoints-and-remotes.md), because elk is the one who connects. You run a broker, and elk connects to it as a client and publishes the values of your devices, when they change. Any MQTT client can then watch the simulation by subscribing to your broker. With `(subscribe #t)` it also takes commands: a publish at `<topic of a point>/set` writes the point.
- **A broker** is an [endpoint](endpoints-and-remotes.md), because clients connect to elk, as they do to a Modbus endpoint. `(endpoint "broker" (mqtt))` serves the MQTT points of the devices that list it: a client subscribes to read them and publishes to a topic to write the point. [Serving a device over MQTT](../mqtt-serve.md) shows it.

The broker is not a full one: it serves the points of its devices and relays between its clients, at QoS 0, 1 or 2. A retained publish at a topic that is no point is kept (up to 32 topics). A publish at a topic that is no point goes to every client whose filters match it. A client can keep its session while it is away (up to 16 of them, in memory), and with `(websocket #t)` a browser can connect over WebSocket. A client's last will is published when its connection ends without DISCONNECT.

## The topic root

The publisher writes to somebody else's broker, so the root of every topic it uses is that broker's own address and port: `127.0.0.1:1883/boiler/temperature`. A broker that elk runs is the root itself, so a client uses `boiler/temperature`, the device prefix and the point topic with no `address:port` in front, and does not need to know what address elk is bound to. A leading `/` of the prefix or the topic is dropped in both.

## What gets published

A device has an MQTT prefix and each of its points has a topic:

```scheme
(remote "broker" (mqtt) (address "127.0.0.1") (port 1883))

(device "boiler"
  (id (modbus 17) (mqtt "/boiler"))
  (point "temperature"
    (id (modbus (holding 0)) (mqtt "/temperature"))
    (type float32) (static 3.14)))
```

The root of every topic is the broker's own address and port, so the value of `temperature` is published at `127.0.0.1:1883/boiler/temperature`: the root, the device prefix and the point topic, joined by `/`. A point without an `(mqtt ...)` id is not published, and neither is a device without a prefix. Two points may not publish at the same topic.

The payload is the value as text: `true` or `false` for bits, decimal digits for integers, the shortest form that reads back exactly for floats, and the text itself for strings.

## When it publishes

A point is published when its value changes, once per change. A point that never changes is published once, when elk connects, and again after every reconnect, so a fresh connection always has the current values.

Messages go out with QoS 0, or with the `(qos 1)` or `(qos 2)` of the remote. With `(retain #t)` the retain flag is set, and the broker keeps the last value of every topic for clients that subscribe later. Without it, a client that subscribes after a publish waits for the next change.

## Staying connected

elk opens the connection itself and retries after a failure, waiting longer each time up to 30 seconds. While the broker is away the simulation keeps running. When the connection returns, elk publishes the current value of every point once more. Changes that happened in between are not replayed.

## Faults

Faults apply to publishes too, with the effects described in [Faults](faults.md): an `error`, `drop` or `sensor-disconnect` suppresses the message, a `delay` holds it, and `corrupt` flips the last byte of the payload.

## What is not there yet

A username and password are supported, and so is TLS to the broker (`(tls ...)` on the remote, port 8883 by default). The broker endpoint asks for a login the same way, and takes `(tls ...)` as well. Without TLS the credentials cross the network in clear text, so use them on a trusted network. The remote has no `unit-id`, `timeout-ms` or serial options, because none of them applies.

## Reading MQTT from your own program

The C and Python client can read and write topics on a broker, which makes it a way to test the receiving side from code, and a way to test a broker that elk runs. See [talking to an MQTT broker in C](../library/library-mqtt-client.md).

## Where next

MQTT uses the same device as every other protocol. The pages below explain the device, the remote that carries it, and the exact payloads in the reference.

- [Devices and points](devices-and-points.md)
- [Endpoints and remotes](endpoints-and-remotes.md)
- [Serving a device over MQTT](../mqtt-serve.md)
- [MQTT remote reference](../config/remote/mqtt.md)
- [MQTT endpoint reference](../config/endpoint/mqtt.md)
