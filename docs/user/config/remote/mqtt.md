# `(remote (mqtt))`

Publishes the MQTT points of the simulated devices to a broker when their value changes.

## Syntax

```scheme
(remote "NAME"
  (mqtt
    (retain #t)         ; optional, default #f
    (qos N)             ; optional, default 0: the QoS of the publishes, 0, 1 or 2
    (subscribe #t)      ; optional, default #f: take commands from the broker
    (username "U")      ; optional
    (password "P")      ; optional, needs a username
    (will-topic "T") (will-message "M") (will-retain #t))   ; optional last will
  (address "IP")        ; optional, default "127.0.0.1"
  (port N)              ; optional, default 1883 (8883 with tls)
  (tls                  ; optional: talk TLS to the broker
    (ca-certificate "ca.pem") (certificate "client.pem") (private-key "client.key")
    (server-name "broker") (verify #t)))
```

## Default

`address "127.0.0.1"`, `port 1883` (`8883` with `(tls ...)`), `retain #f`, `qos 0`, `subscribe #f`, no `username` or `password`, no will, no TLS.

## Valid in

- the top level of the file, in any position, like every [`(remote ...)`](remote.md)
- `(mqtt ...)` in `(remote ...)`, where elk is the client of a broker, and in an [`(endpoint ...)`](../endpoint/mqtt.md), where elk is the broker (only `username` and `password` apply there)

## Behaviour

`(mqtt ...)` turns the remote into an MQTT 3.1.1 publisher instead of a Modbus client. It is not
a Modbus client of any device and does not answer requests, so a `(gateway ...)` may not name it, and
[`remote-write`](remote-write.md) and [`remote-read`](remote-read.md) name a topic of it instead of a
Modbus point: elk connects to the broker and pushes the
device values, so any MQTT client can watch the simulation. A context has at most 8 remotes,
MQTT publishers and Modbus clients together.

**The topic.** A device is published below the prefix of its `(id (mqtt "/prefix"))`; each point
whose `(id ...)` has an `(mqtt "/topic")` is published at

```text
broker-address:port/prefix/topic
```

The root is the `address` and `port` of the remote. The three pieces are joined with one `/`, and a
leading `/` in the prefix or the topic is dropped, so `(address "192.168.1.20") (port 1883)`,
`(id (modbus 1) (mqtt "/boiler"))` and `(mqtt "/temperature")` publish at
`192.168.1.20:1883/boiler/temperature`.

A point without `(mqtt ...)` is not published, and neither is a device without a prefix. A point
with a topic on a device without a prefix is an error. With `(count N)` only the first copy is
published. No two points may publish at the same topic, compared as published: `(mqtt "/t")` and
`(mqtt "t")` are one topic, and so are prefix `/a` with topic `/b/c` and prefix `a/b` with topic
`c` on two devices. The check covers the devices of earlier files of the context too.

**When it publishes.** A point is published when its value changes, once per change, with QoS 0 and
the retain flag clear (`(qos 1)` or `(qos 2)` raise the QoS), or set with `(retain #t)`: then the broker keeps the last value of every topic and hands
it to a client that subscribes later or reads it with [`elk_client_read()`](../../library/library-mqtt-client.md). After every connection elk publishes the points once more, so a fresh broker
connection has the current values. Devices and points added after elk connected (another
config file, or the C and Python calls) are published too, from the next poll on. Every changed point is published however many change at
once: elk queues up to 16 publishes on the connection, and the rest go out as soon as the broker
has taken those. The payload is the value as text: `true` or `false` for bits,
the decimal digits for integers, the shortest round-trip form for floats and the text for string
points.

**Options.** `(mqtt (retain #t) (username "U") (password "P"))` holds the options of the publisher. `retain` sets the retain flag of what is published. `username` and `password` (1 to 127 bytes each) go into the CONNECT, so a broker that needs a login accepts the connection; a password needs a user name. A broker that refuses them closes the connection, elk logs the return code and its reason (`4: bad user name or password`, `5: not authorized`) and retries with the backoff below. Without `(tls ...)` both cross the network in clear text: use them on a trusted network, and keep a config file that holds a password out of version control.

**Commands.** With `(subscribe #t)` elk subscribes to the broker after every connection and takes a publish at `<topic of a point>/set` as a write to that point: with the devices above, `7` published at `192.168.1.20:1883/boiler/temperature/set` sets the temperature, and elk then publishes the new value at the topic of the point. The write is a client write, with the rules of a publish to a [broker endpoint](../endpoint/mqtt.md): the point's `access` and range, [client writes](../behaviours/client-writes.md), [`on-write`](../actions/on-write.md) and the payload as text of the point's type. A publisher has no per-message `delay` or `error` answer to give, so a command is applied or refused when it arrives, and a refused one is logged at debug level. A retained command is ignored: it would be applied again after every reconnect. elk subscribes with the filter `address:port/#`, so it also receives its own publishes and ignores them, as it does every topic that is no command.

**Function calls.** With `(subscribe #t)` a publish at `<prefix>/<topic of a function>` (no `/set`) calls a [function](../device/function.md) that has an `(mqtt ...)` id, as on a broker endpoint: the matching `(on (mqtt ...))` case runs and its reply is published at `<topic>/response`, never retained, at the publisher's `qos`. With the devices above and a function `(id (mqtt "/reset"))` on `boiler`, publish at `192.168.1.20:1883/boiler/reset`. A function that shares its topic with a point is not called this way, since that topic carries the point's values. A message larger than 1 KiB is skipped.

**QoS.** At `(qos 1)` or `(qos 2)` elk completes the acknowledgement exchange of every publish and has at most 16 waiting for it at once; further changes wait their turn. A publish that the broker does not acknowledge within 20 s gives its place back and is not sent again: after a reconnect every point is published anew. The [`delay`](../faults/delay.md) fault holds publishes as at QoS 0.

**Last will.** `will-topic` (the topic as on the wire: no `address:port` root is added) and `will-message` (at most 128 bytes, empty when absent) make the broker publish the message when the connection ends without DISCONNECT. elk's publisher never sends DISCONNECT, so the will is published whenever the publisher goes away, a clean stop included. `will-retain` sets the retain flag of it.

**The connection.** elk opens the connection itself, with a clean session and the remote name as
the client id. A TCP connection that is not established within 5 s, or whose CONNECT gets no CONNACK within 10 s,
is dropped. A connection that fails or drops is retried with an exponential backoff from 500 ms
up to 30 s; a connection that stayed up for 10 s resets the backoff. Every 60 s of silence elk
sends a PINGREQ, and a PINGRESP that arrives more than 10 s late drops the connection. There is no
`unit-id`, `timeout-ms`, `retries` or `byte-timeout-ms`, and no `path` or serial options: the options of the
Modbus client transports do not apply.

**TLS.** `(tls ...)` makes the connection to the broker TLS, with the options of a [Modbus remote](remote.md): `ca-certificate` is the CA that signed the broker (the system trust store when absent), `certificate` and `private-key` present a client certificate (the key may be in the certificate file), `server-name` is the name the broker's certificate must carry and is sent as SNI (the `address` when absent), and `verify #f` trusts any certificate and name. The connection needs TLS 1.2 or newer. The CONNECT, with the credentials, is sent once the handshake is done. The handshake has its own 5 s timeout, which starts when the TCP connection is up, and a broker whose certificate is not trusted, or does not carry the name, is retried with the backoff of the connection, each failure logged as a warning with the reason. The files are read when the remote is created, so a missing file is an error at load time. A build without TLS (`WITH_TLS=0`) rejects `(tls ...)`.

**Device faults.** A fault is decided once per publish, like a Modbus request decides it once per
request. The protocol-neutral [`error`](../faults/error.md) has no per-message code in MQTT 3.1.1:

| Fault | Effect on the publish |
|---|---|
| [`error`](../faults/error.md) | suppressed (`code` has no meaning here) |
| [`drop`](../faults/drop.md) | suppressed |
| [`sensor-disconnect`](../faults/sensor-disconnect.md) | suppressed |
| [`delay`](../faults/delay.md) | held for `delay-ms`, then sent; every change is held on its own (up to 16 at once, a change past that waits until one is sent) |
| [`restart`](../faults/restart.md) | published, then the device restarts |
| [`corrupt`](../faults/corrupt.md) | the last payload byte is flipped (XOR `0xFF`) |

## Errors

- `remote 'NAME': unit-id is not valid for the mqtt transport (the publisher polls the devices itself)`: remove the client option; `timeout-ms`, `retries` and `byte-timeout-ms` give the same error.
- `remote 'NAME': unknown option 'retain'`: `retain`, `qos`, `subscribe`, `username` and `password` are written inside `(mqtt ...)`, and only a publisher has it.
- `remote 'NAME': an MQTT password needs a user name`, `remote 'NAME': an MQTT user name and password are at most 127 bytes`: add the user name or shorten the credential. An empty string is the same as none.
- `remote 'NAME': path is not valid for the mqtt transport`: a broker is a network connection, not a serial line.
- `remote 'NAME': tls private-key needs a certificate`: a key without its certificate: add the certificate, or drop the key.
- `remote 'NAME': the broker address does not resolve or its TLS settings do not load`, with the reason in the log: a CA, certificate or key file that cannot be read or does not match, found when the remote is created; the log has the reason.
- `tls: built without TLS support`: the binary was built with `WITH_TLS=0`.
- `TLS handshake failed` in a warning, followed by a retry: the certificate of the broker is not signed by the CA in `ca-certificate`, does not carry the name (set `server-name`), or the port is not a TLS port.
- `remote 'NAME': address 'ADDRESS' must be an IP address (a name would be resolved while the servers wait)`: write the broker address as an IP literal.
- `endpoint: write (modbus ...) or (mqtt ...), not both`: an endpoint serves one protocol; to publish to a broker write a `(remote ...)`, and to serve one use a second endpoint.
- `device 'NAME': point 'P' has (mqtt ...) but the device has no (id (mqtt "/prefix"))`: add the device prefix.
- `point 'X': another point of the device publishes this mqtt topic`: give each point its own topic.
- `devices 'A' and 'B' publish the same mqtt topic 'TOPIC' (points 'P' and 'Q')`: two devices whose prefix and topic join to one topic; change a prefix or a topic.
- `device 'NAME': gateway names remote 'REMOTE', an mqtt publisher; a gateway needs a Modbus remote`: an MQTT remote forwards nothing; name a Modbus remote.
- `remote 'REMOTE' is an mqtt publisher; it takes no Modbus requests`: a `remote-write` or `remote-read` gave the MQTT remote a Modbus point; write `(mqtt "TOPIC")`.
- `(id (modbus N) (mqtt "PREFIX")): the mqtt prefix must be 1 to 127 bytes without '+' or '#'`: use a literal prefix.
- `(point "P" (id (mqtt "TOPIC")) ...): the mqtt topic must be 1 to 255 bytes without '+' or '#'`: use a literal topic.

## Examples

```scheme
(remote "broker" (mqtt) (address "127.0.0.1") (port 1883))

(device "boiler" (id (modbus 17) (mqtt "/boiler"))
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32) (static 3.14))
  (point "switch" (id (modbus (coil 0)) (mqtt "/switch"))))
```

`127.0.0.1:1883/boiler/temperature` carries `3.14` and `127.0.0.1:1883/boiler/switch`
`true` or `false` whenever the point changes.

## See also

- [remotes](remote.md)
- [point](../points/point.md)
- [id](../device/id.md)
- [link](../endpoint/link.md)
- [error](../faults/error.md)
