# Talking to an MQTT broker from C

In this page we read, write and follow topics on an MQTT broker from our own C program, which is a handy way to test the receiving side of what elk publishes. The protocols elk speaks today are Modbus and MQTT, and the client speaks both through the same calls, so most of what you know from [reading and writing a Modbus server](library-client.md) carries over.

## Open a client for a broker

A broker is read and written with the same two calls, @ref elk_client_read "elk_client_read()" and @ref elk_client_write "elk_client_write()": the framing of the client says which protocol is spoken. Open the client with `ELK_TRANSPORT_MQTT` (`address` and `port` of the broker, port 0 is 1883, `client_id` names the client, `"elk-client"` when NULL). The target is the same @ref elk_target_t "elk_target_t", with the topic in an `ELK_MQTT()` id (exactly as it is on the wire) in place of the table and address, and `type` the type of the payload; the value is an @ref elk_value_t "elk_value_t":

```c
elk_client_options_t o = { 0 };
o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MQTT;
o.link.tcp.port      = 1883;
elk_client_open(&o, &c);

elk_target_t temp   = { .ids[1] = ELK_MQTT("127.0.0.1:1883/boiler/temperature"), .type = ELK_TYPE_F32 };
elk_target_t enable = { .ids[1] = ELK_MQTT("boiler/set/enable"), .type = ELK_TYPE_BOOL };
elk_value_t  v;
elk_value_t  on = ELK_BOOL(true);

if (elk_client_read(c, &temp, &v) == ELK_ERR_NO_VALUE)
	puts("the broker holds no value for the topic");
else
	printf("%g\n", v.value.as_f32);
elk_client_write(c, &enable, &on);
```

### Read

A read returns the retained message of the topic. It subscribes, takes the retained message that the broker sends at once, and unsubscribes. It never waits for a later publish, so a topic with no retained message gives `ELK_ERR_NO_VALUE` right away: a PINGREQ behind the SUBSCRIBE tells that the broker has nothing to send, so the call does not wait for the timeout. `unit` is not used.

The payload is parsed as the target's type:

- `true`, `false`, `1` or `0` for a bool;
- decimal digits for an integer, which must fit the type;
- a number for a float;
- the bytes for a string.

A payload that is not of that type gives `ELK_ERR_FRAME`.

### Write

A write publishes the value as text with QoS 0 and the retain flag of the options (`retain`, clear by default), then a PINGREQ checks that the broker took it. The text is `true` or `false`, decimal digits, the shortest text that parses back to the same float, or the text itself. The value is of the type of the target, as for Modbus.

### Topics

A topic has 1 to 255 bytes and no `#` or `+`. The topics that elk's own MQTT publisher uses start with the broker's `address:port` (see [MQTT publication](../config/remote/mqtt.md)), so a read of one of its points names that root too. The publisher of a remote sets the retain flag only when the remote has `(retain #t)`: without it a broker holds nothing for those topics, and a read gives `ELK_ERR_NO_VALUE`.

### The connection

The connection stays open between calls, and is made again once when the broker closed it. `retries` and `byte_timeout_ms` do not apply.

- **TLS.** With `tls.enabled` the connection is TLS (port 0 means 8883), and the server is checked as described in [TLS](library-client.md#tls). The publisher of an MQTT remote takes the same `tls` options in `elk_add_remote()` (port 0 means 8883 there too).
- **Credentials.** `username` and `password` (1 to 127 bytes each, and a password needs a user name) go into the CONNECT. A broker that refuses them gives `ELK_ERR_IO`, with the return code and its reason in `elk_client_last_error()`: `4: bad user name or password` or `5: not authorized`. Without TLS they cross the network in clear text, so use them on a trusted network only.
- **Modbus calls.** The Modbus per-function-code calls on an MQTT client fail with `ELK_ERR_INVALID`, and so does a target with no topic.

## Follow a topic

A read returns one value. To follow a value that a server pushes (an MQTT topic), subscribe: @ref elk_client_subscribe "elk_client_subscribe()" adds a topic to an @ref elk_mailbox_t "elk_mailbox_t", a queue like a mail box that takes the messages of many topics (and of up to 4 clients) in the order they arrive, and @ref elk_mailbox_receive "elk_mailbox_receive()" takes them out. The target is the same @ref elk_target_t "elk_target_t": the `ELK_PROTOCOL_MQTT` id is the topic filter (`+` and `#` allowed) and `type` the type the payloads are read as.

```c
elk_mailbox_t* inbox = NULL;
elk_message_t  message;
elk_target_t   temperatures = { .ids[1] = ELK_MQTT("boiler/+/temperature"), .type = ELK_TYPE_F32 };
elk_target_t   alarm        = { .ids[1] = ELK_MQTT("boiler/alarm"),         .type = ELK_TYPE_BOOL };

elk_mailbox_create(&inbox);
elk_client_subscribe(c, &temperatures, inbox);
elk_client_subscribe(c, &alarm, inbox);

while (elk_mailbox_receive(inbox, 1000, &message) == ELK_OK)
	printf("%s = %g\n", message.topic, message.value.type == ELK_TYPE_BOOL ?
	       (double)message.value.value.as_bool : (double)message.value.value.as_f32);

elk_mailbox_destroy(inbox);
```

- The broker sends the retained message of a filter at once, so it is in the mailbox when `elk_client_subscribe()` returns. Later messages are read from the connection while the program waits in `elk_mailbox_receive()` (or makes another call of the client): there is no thread and no callback, so a program that wants callbacks drains the mailbox from its own loop. With timeout 0 it only takes what already arrived.
- A mailbox holds 64 messages. When it is full the **oldest** message is dropped, so a program that does not keep up sees the latest values; @ref elk_mailbox_dropped "elk_mailbox_dropped()" counts the messages lost that way, those with a payload above 256 bytes and those that are not a value of the type of their subscription (they are skipped).
- The subscriptions are made again when the connection is lost and the client connects again (the wait returns `ELK_ERR_IO` once for the loss). @ref elk_client_unsubscribe "elk_client_unsubscribe()" ends one. A client holds 8 subscriptions. A Modbus client has none: it gets `ELK_ERR_INVALID`.
- A mailbox and the clients that feed it are used from one thread at a time. A string payload is in the message's own `text`, and `value.text` is NULL, so the struct can be copied. Destroying the mailbox or closing a client in either order is safe.

## Where next

- [Publish a device to MQTT](../mqtt-publish.md) for the sending side, which you can point this client at.
- [MQTT publication](../config/remote/mqtt.md) for the exact topics and payloads elk publishes.
- [Talking to an MQTT broker from Python](../python/python-mqtt-client.md) for the same calls in Python.
- [Reading and writing a Modbus server from C](library-client.md) for the options, errors and threading rules that every client shares.
