# `(endpoint (mqtt ...))`

Makes the endpoint an MQTT 3.1.1 and 5 broker for the MQTT points of its devices, in place of `(modbus ...)`.

## Syntax

```scheme
(endpoint "NAME"
  (mqtt
    (username "U")      ; optional: the login a client must give
    (password "P")      ; optional, needs a username
    (websocket #t))     ; optional, default #f: take MQTT over WebSocket as well
  (address "IP")        ; optional, default "127.0.0.1"
  (port N)              ; optional, default 1883 (8883 with tls)
  (idle-timeout-ms N) (seed N) (tls ...) (http ...) (fault ...))
```

`(mqtt)` with no options is an anonymous broker.

## Default

An endpoint without `(mqtt ...)` or `(modbus ...)` is Modbus TCP. With `(mqtt)`: `address "127.0.0.1"`, `port 1883` (`8883` with `(tls ...)`), no login, no TLS, `idle-timeout-ms 0`.

## Valid in

- an [`(endpoint ...)`](endpoint.md) on the `tcp` link, instead of `(modbus ...)`: the two exclude each other
- the keys `port`, `address`, `seed`, `idle-timeout-ms`, `tls`, `http` and `fault` of the endpoint apply; the Modbus settings (`baud`, `frame-gap-ms`, `broadcast-execute`, ...) and the serial ones do not

## Behaviour

The endpoint serves the points that have an MQTT topic, `(id (mqtt "/topic"))`, of the devices that list it in [`(endpoints ...)`](../device/endpoints.md), and a device bound to it needs an MQTT prefix, `(id (mqtt "/prefix"))`. It does not need a Modbus unit id, and two devices with one unit id may share a broker (they may not share a Modbus endpoint). The topic a client uses is the prefix and the topic joined with one `/`, without the leading `/`: `(id (modbus 1) (mqtt "/boiler"))` and `(id (mqtt "/temperature"))` make `boiler/temperature`. A point without a topic, and one whose [`access`](../points/point.md) is `write-only` or `private`, is not served.

- **Subscribing.** A client that subscribes gets the current value of every point its filter matches at once, with the retain flag set, and then every change (a ramp, a machine, a Modbus client, a host write) without it. `+` and `#` work, `#` does not match a `$` topic. The QoS asked for is granted (0, 1 or 2).
- **QoS to subscribers.** A message goes out at the highest QoS of the client's filters that match it, and a relayed or retained message of another client at no more than it was published with; `$SYS` topics are sent at QoS 0. A client has at most 16 publishes waiting for their PUBACK, or PUBREC and PUBCOMP: until one is done elk sends it nothing more, and then the latest value of each point that changed. Nothing is sent twice on one connection, and a publish that is not acknowledged within 20 s gives its place back.
- **Persistent sessions.** A client that connects with CleanSession=0 and a client id keeps its session when the connection ends: its subscriptions, the publishes it did not acknowledge, the QoS 1 and 2 messages of other clients that arrive meanwhile (up to 4 KiB) and which points of its QoS 1 and 2 subscriptions changed. When it connects again it gets the unacknowledged publishes again (marked DUP), then the queued messages and the latest value of each changed point, not every value it passed through. QoS 0 messages are not queued. The broker keeps 16 such sessions in memory: the oldest gives way to a new one, a restart forgets them, and a CONNECT with CleanSession=1 forgets the session of its id.
- **WebSocket.** With `(websocket #t)` the same port also takes MQTT over WebSocket (RFC 6455): `ws://address:port/`, or `wss://` with `(tls ...)`, with any path, for browser clients such as MQTT.js. A connection that starts with an HTTP upgrade request is a WebSocket one, any other is plain MQTT. The `mqtt` subprotocol is chosen when offered, the MQTT stream travels in binary frames cut anywhere, and login, limits and everything above are the same. A browser lets any web page open such a connection, so give the broker a login if the machine also browses the web. The request (headers included) is at most 4 KiB. The publisher remote and the client connect over TCP only.
- **Functions.** A publish at the topic of a [function](../device/function.md#behaviour) calls it; the reply is published at `<topic>/response`.
- **MQTT 5.** A client speaking MQTT 5 is served on the same port as 3.1.1 ones, and messages pass between them.
  - The properties of a message (user properties, content type, payload format, response topic, correlation data, message expiry) reach MQTT 5 subscribers, also for retained and queued messages and wills; 3.1.1 subscribers get the message without them. A message past its expiry is not delivered.
  - A refused write is answered with a reason code: `0x87` (read-only or vetoed), `0x99` (the payload is no value of the point's type), `0x83` (out of range or machine-driven). 3.1.1 has no such answer.
  - A session lasts for the client's Session Expiry Interval, in one of the same 16 places; a will waits for its Will Delay Interval and is dropped if the client returns first.
  - Subscriptions take No Local (for messages of clients, not for point values), Retain As Published and Retain Handling; SUBACK and UNSUBACK carry reason codes.
  - A [function](../device/function.md) call with a Response Topic is answered there, with its Correlation Data.
  - The client's Receive Maximum and Maximum Packet Size are honoured; a message larger than the latter is not sent to it.
  - Not offered, and said so in CONNACK: topic aliases, subscription identifiers, shared subscriptions, enhanced authentication (`AUTH`). Packets stay limited to 1 KiB. The broker sends DISCONNECT only when another connection takes over a client id.
  - The [publisher remote](../remote/mqtt.md) and the [client](../../library/library-client.md) speak 3.1.1.
- **Publishing.** A publish to the topic of a point writes it, exactly as a Modbus client writing the same value would: a point whose `access` is `read-only` or `private`, driven by a machine or given a value outside its range refuses it, a [client write](../behaviours/client-writes.md) turns a ramp into a static value, and the device's [`on-write`](../actions/on-write.md) actions run. The payload is text of the point's type (`true`, `false`, `1`, `0`, decimal digits, a number, or the text of a string point). MQTT 3.1.1 cannot say no, so a refused write is acknowledged like any other (QoS 1 and 2 are accepted) and only counted in [`elk_mqtt_writes_total`](../../observability/metrics/metrics.md) and logged at debug level. A publish to a topic that is no point is relayed to every client whose filters match it (the publisher included); a topic that starts with `$` is not relayed. With the retain flag the message is also kept and sent with the flag set to every later subscriber; an empty retained payload forgets the topic. The broker keeps 32 such topics (in memory: a restart forgets them). A client has 4 KiB of relayed messages waiting; what does not fit is dropped and counted in [`elk_mqtt_relayed_total`](../../observability/metrics/metrics.md).
- **Status topics.** A client that subscribes to them by name (`#` and `+` at the start do not match a `$` topic) gets `$SYS/broker/version`, `uptime`, `clients/connected`, `messages/received`, `messages/sent`, `publish/messages/received` and `publish/messages/sent`: at once with the retain flag, then every 10 seconds.
- **Sessions.** A client id that connects again closes the older connection. Only clean sessions exist: a client that asks for a persistent session is refused. A last will is published, as a publish of that client, when its connection ends without DISCONNECT (it writes a point or is relayed; not when the broker itself stops). A client that is silent for 1.5 times its keep-alive is closed, and so is one that does not send CONNECT within 10 seconds.
- **Login.** With `username` (and `password`) a client must give the same, or its CONNECT is refused with return code 4 (bad user name or password). Without TLS the login crosses the network in clear text.
- **Faults.** The `error`, `drop` and `sensor-disconnect` faults of a device suppress the publishes of its points, `corrupt` flips the last byte of one, `delay` holds it (a fast point is then conflated: the client gets its latest value), and `restart` restarts the device after one. On a write the fault decides the acknowledgement only; the write is applied. The faults of the endpoint act on every MQTT packet, `disconnect` included.
- **`--health`.** `elk --health` of a broker connects as an MQTT client with its login, subscribes and pings, and exits 0 when the broker answers.
- **Limits.** 32 clients, 4096 points, 16 topic filters per client, a client packet of at most 1 KiB.

## Errors

- `endpoint: write (modbus ...) or (mqtt ...), not both`: an endpoint speaks one protocol.
- `endpoint: framing mqtt is not valid on link udp`: an MQTT broker runs on a `tcp` link.
- `mqtt: an MQTT password needs a user name`: give `(username ...)` too, or drop the password.
- `mqtt: an MQTT user name and password are at most 127 bytes`: shorten them.
- `endpoint: baud is not valid for transport mqtt`: the Modbus and serial keys do not apply to a broker; remove the key.
- `device 'X': endpoint 'E' is an MQTT broker and serves it, but it has no (id (mqtt "/PREFIX")); add one, or list other endpoints with (endpoints ...)`: give the device a prefix.
- `tls: built without TLS support`: this build has no TLS (see [tls](tls.md)).

## Examples

```scheme
(endpoint "plant" (port 1502))
(endpoint "broker" (mqtt (username "operator") (password "s3cret")) (port 1883))

(device "boiler" (id (modbus 1) (mqtt "/boiler")) (endpoints "plant" "broker")
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32) (static 21.5))
  (point "running" (id (mqtt "/running")) (type bool) (static on)))
```

A client subscribed to `boiler/#` gets `boiler/temperature` and `boiler/running`; a publish of `true` or `false` to `boiler/running` writes the point, and Modbus clients of `plant` see the temperature but never `running`.

## See also

- [Serving MQTT from C and Python](../../library/library-mqtt-serve.md)
- [`(remote (mqtt))`](../remote/mqtt.md), the other direction: elk as a client of somebody else's broker
- [Metrics](../../observability/metrics/metrics.md)
