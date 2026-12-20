# Endpoints and remotes

elk talks to the outside in two directions. This page explains which is which, so you know whether to write an `endpoint` or a `remote`.

## Who opens the connection

Ask one question: who connects to whom?

- When your SCADA, PLC or test script connects **to elk** and asks for values, elk is the server. You declare an **endpoint**: a transport, an address and a port (or a serial line).
- When **elk connects out**, to a broker or to a real PLC, you declare a **remote**.

An endpoint waits. A remote dials. Nothing is connected when a file is loaded; a remote connects when it first has something to do and reconnects after a failure.

## Endpoints

An endpoint serves the devices of the context to whoever connects. Modbus has ten ways to do that: TCP (with optional TLS), UDP, and RTU or ASCII over a serial line, a PTY, TCP or UDP. The [transports page](../transports/transports.md) explains the differences. Several endpoints can serve the same devices at once, so one device can answer on TCP and on a serial line.

elk binds TCP and UDP endpoints to loopback by default, so a fresh config accepts only local clients. Bind to `0.0.0.0` when you mean to serve a network.

## Remotes

Today a remote is one of two things.

**A Modbus client**, aimed at a real PLC. Your simulated device can then reach out: when a point is written, an action can write the value on to the PLC, or read from it. This is how you test the machines and gateways around a real controller with a simulated one in front.

**An MQTT publisher**, aimed at a broker. elk pushes the values of the simulated devices to it, and any MQTT client can watch the simulation. The remote does not answer requests. elk can also be the broker: an endpoint with `(mqtt)` serves the MQTT points of its devices to the clients that connect. [MQTT](mqtt.md) has the details.

```scheme
(endpoint "pumps" (port 1502))
(remote "broker" (mqtt) (address "127.0.0.1") (port 1883))

(device "boiler"
  (id (modbus 17) (mqtt "/boiler"))
  (point "temperature"
    (id (modbus (holding 0)) (mqtt "/temperature"))
    (type float32) (static 3.14)))
```

Here one device is served to Modbus clients on port 1502 and published to a broker at the same time.

## Why the two are separate

A device does not belong to an endpoint or to a remote. The device holds the values; endpoints and remotes are doors into the context. That is why you can add a transport without touching a device, and why a device written for one protocol can be given another by adding an id for it, such as an `(mqtt ...)` id.

## Health of a link

Each endpoint and each remote has a state: `starting`, `up`, `down` or `stopped`. A test that pulls one link sees that one go down while the others stay up. The state is on `/metrics`, in the control API and in the web UI, and a program that embeds elk reads it with `elk_health()`. [Supervision](supervision.md) explains what each state means.

## Where next

Endpoints and remotes carry a device to the outside. The pages below explain the device they carry, how MQTT uses a remote, and the keys that configure both.

- [Devices and points](devices-and-points.md)
- [MQTT](mqtt.md)
- [Config reference: endpoint](../config/endpoint/index.md) and [remote](../config/remote/index.md)
