# Protocols

> **Summary:** One table of the protocols elk speaks and where each one is described, so you know where to look, and where a new protocol will go.

A device in elk does not belong to a protocol. A point carries one *id* for each protocol that should
reach it (`(id (modbus (holding 0)))`), and an endpoint or a remote decides how the device is
reached. The pages are grouped the same way: what is the same for every protocol first, then one
place for each protocol.

| Protocol | elk is | Reference | Explanation | Embedding |
|---|---|---|---|---|
| Modbus | the server of an endpoint | [Modbus support](modbus/modbus-overview.md), [function codes](modbus/function-codes.md) and [transports](transports/transports.md) | [Devices and points](explanation/devices-and-points.md) | [C client](library/library-client.md), [Python client](python/python-client.md) |
| MQTT | the client of a broker (a remote), and a broker (an endpoint) | [the MQTT remote](config/remote/mqtt.md) and [the MQTT endpoint](config/endpoint/mqtt.md) | [MQTT](explanation/mqtt.md) and [Publish a device to MQTT](mqtt-publish.md) | [C client](library/library-mqtt-client.md), [C broker](library/library-mqtt-serve.md), [Python client](python/python-mqtt-client.md) |

## What is the same for every protocol

- [Devices and points](explanation/devices-and-points.md): the model that every protocol reads.
- [Endpoints and remotes](explanation/endpoints-and-remotes.md): who serves and who connects.
- [Faults](explanation/faults.md): `delay`, `drop`, `error` and the others mean the same thing everywhere; `error`
  is an exception in Modbus and a suppressed publish in MQTT.
- [Supervision](explanation/supervision.md): the health of every endpoint and remote.

## A new protocol

A protocol gets a row in the table above, an id key on points, a section of the reference under its
own name, and an explanation page. The plan for further protocols is in the
[roadmap](https://github.com/BolvicBolvicovic/elk/blob/main/docs/dev/roadmap.md).
