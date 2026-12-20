# Publish a device to MQTT

In this guide we get the values of a simulated device onto an MQTT broker, so that a gateway or a test script can subscribe to them. You need a broker running. If you want to know how the pieces fit first, read [MQTT](explanation/mqtt.md).

## Write the config

elk connects to the broker as a client, so the broker is a `remote`. Each device gets a prefix, and each point you want to publish gets a topic:

```scheme
(remote "broker" (mqtt (retain #t)) (address "127.0.0.1") (port 1883))

(device "boiler"
  (id (modbus 17) (mqtt "/boiler"))
  (point "temperature"
    (id (modbus (holding 0)) (mqtt "/temperature"))
    (type float32)
    (ramp (from 20) (to 25) (step 1) (every-ms 1000) (mode wrap))
(access read-only))
  (point "running"
    (id (modbus (coil 0)) (mqtt "/running"))
    (static #t)))
```

Let's go over the parts that matter for MQTT.

- `(remote "broker" (mqtt) ...)` names the broker. The address must be an IP address, and the port defaults to 1883 when you leave it out.
- `(retain #t)` asks the broker to keep the last value of every topic, so a client that subscribes later still gets the current value. Leave it out and a late subscriber waits for the next change.
- `(mqtt "/boiler")` in the device id is the prefix, and `(mqtt "/temperature")` in a point id is the topic. A point without a topic is not published. This example keeps its Modbus ids, so the same points can be served over a Modbus endpoint too; add an `(endpoint ...)` if you want that.

Check the file before you start anything:

```bash
./elk --check boiler.scm
```

It prints nothing when the file is valid.

## Start elk and watch the topics

Start elk, then subscribe to everything on the broker. With the Mosquitto tools that is:

```bash
./elk boiler.scm
mosquitto_sub -h 127.0.0.1 -t '#' -v
```

You should see one line per topic and value. Every topic starts with the broker's address and port, then the prefix, then the point topic:

```text
127.0.0.1:1883/boiler/temperature 21
127.0.0.1:1883/boiler/running true
```

The temperature appears again each second, because the ramp changes it. `running` appears once, because a static point never changes. Bits publish as `true` or `false`, integers as digits, floats in the shortest form that reads back exactly, and strings as themselves.

When elk reconnects to the broker, it publishes the current value of every point again, so a new connection never starts empty.

## If the broker wants a login

Add `(username "U")` and `(password "P")` to the remote. A password needs a user name. Without TLS the credentials cross the network in clear text: add `(tls (ca-certificate "ca.pem"))` to the remote (see [the remote's TLS](config/remote/mqtt.md)), or use them on a trusted network only, and keep the file out of version control.

## If nothing arrives

- **elk logs a return code.** The broker refused the login. `4` means a bad user name or password, `5` means not authorized. elk retries, waiting longer each time up to 30 seconds.
- **A topic is missing.** The point has no `(mqtt ...)` id, or the device has no prefix. `elk --check` rejects a point with a topic on a device without a prefix.
- **The broker is not on this machine.** Put its IP address in `address`. A host name is rejected, because a name would be resolved while the servers wait.

The full list of errors is in the [MQTT remote reference](config/remote/mqtt.md#errors).

## Next

The device now reaches a broker. You can make the publish fail on purpose, or read the topics from code:

- Break the publish on purpose with a [fault](explanation/faults.md): a `delay` holds each message, a `drop` suppresses it.
- Read the topics from your own program with the [C](library/library-mqtt-client.md) or [Python](python/python-mqtt-client.md) client.
