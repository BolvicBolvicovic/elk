# Talking to an MQTT broker from Python

In this page you read, write and follow topics on an MQTT broker from Python. It is a handy way to test the receiving side of what elk publishes. The protocols elk speaks today are Modbus and MQTT, and `elk.Client` speaks both: the transport you pass says which one, so what you know from [reading and writing a Modbus server](python-client.md) carries over.

## Read and write a topic

Open the client with `transport="mqtt"`. The port is 1883 unless you say otherwise, and `client_id=` names the client. Then `read()` and `write()` take `mqtt="topic"` in place of the table and address:

```python
with elk.Client(transport="mqtt", address="127.0.0.1") as c:
    print(c.read(mqtt="127.0.0.1:1883/boiler/temperature", type="f32"))   # 21.5
    c.write(mqtt="boiler/set/enable", type="bool", value=True)
```

Let's look at what each call does:

- A read returns the *retained* message of the topic, parsed as `type`. It never waits for a later publish. A topic with no retained message raises `ElkError` with `Status.NO_VALUE`.
- A write publishes the value as text with QoS 0. With `retain=True` on the client, the retain flag is set, so the broker keeps the value for a later `read()`. (`Context.add_remote(..., retain=True)` does the same for the topics elk publishes.)
- `username=` and `password=` log in. A broker that refuses them raises `ElkError` with `Status.IO` and the reason in the message.
- `tls=True` encrypts the connection and moves the default port to 8883. The checks are those of the [TLS client](python-client.md#byte-timeout-and-tls). Without it, the user name and password cross the network in clear text.

The Modbus-only calls, such as `read_write_registers()`, raise `ElkError` on an MQTT client, and so does a `count` in `read()`.

## Follow a topic

A read gives you one value. To follow a topic instead, subscribe into a `Mailbox`: a queue that takes the messages of many topics (and of up to 4 clients) in the order they arrive. `receive()` waits for the next message and raises `ElkError` with `Status.TIMEOUT` when none comes in time.

```python
with elk.Mailbox() as inbox, elk.Client(transport="mqtt") as c:
    c.subscribe("boiler/+/temperature", inbox, "f32")
    c.subscribe("boiler/alarm", inbox, "bool")
    while True:
        message = inbox.receive(timeout_ms=1000)       # Message(topic, value, time_ms)
        print(message.topic, message.value)
```

When the mailbox is full, the oldest message is dropped, and `mailbox.dropped` counts them. So a program that does not keep up still sees the latest values.

Messages are read from the connection while the program waits in `receive()`. That means you use one thread for the mailbox and the clients that feed it. `AsyncClient.subscribe()` exists for symmetry; in asyncio, run `receive()` in an executor and make no other call of the client meanwhile.

## Where next

- [Publish a device to MQTT](../mqtt-publish.md) for the sending side, which you can point this client at.
- [Talking to an MQTT broker from C](../library/library-mqtt-client.md) for the payload format, the topic rules and the details of the retain flag.
- [Reading and writing a Modbus server from Python](python-client.md) for the options, errors and threading rules that every client shares.
