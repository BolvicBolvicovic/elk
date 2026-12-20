# Serve a device over MQTT

In this guide we make elk an MQTT broker for the points of a simulated device, so that a gateway, a dashboard or a test script can subscribe to them and write them, with no broker of your own. If you want to publish to a broker that you run instead, read [Publish a device to MQTT](mqtt-publish.md); [MQTT](explanation/mqtt.md) explains how the two fit.

## Write the config

The broker is an `endpoint` with `(mqtt)` in place of `(modbus ...)`. Each device gets a prefix, and each point you want to serve gets a topic:

```scheme
(endpoint "plant" (port 1502))
(endpoint "broker" (mqtt (username "operator") (password "s3cret")) (port 1883))

(device "boiler"
  (id (modbus 1) (mqtt "/boiler"))
  (endpoints "plant" "broker")
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32)
    (ramp (from 40) (to 80) (step 0.5) (every-ms 1000) (mode bounce)))
  (point "setpoint" (id (modbus (holding 2)) (mqtt "/setpoint")) (static 60))
  (point "running" (id (mqtt "/running")) (type bool) (static on)))
```

- `(endpoint "broker" (mqtt ...))` is the broker. The login is optional (`(mqtt)` accepts any client), and the port defaults to 1883. Add `(tls ...)` to serve TLS, which moves the default port to 8883.
- `(endpoints "plant" "broker")` serves the device over Modbus too. A device served only by the broker needs no unit id, but needs the prefix, `(mqtt "/boiler")`.
- The topic of a point is the prefix and its topic without the leading `/`: `boiler/temperature`. There is no `address:port` in front.
- `running` has no Modbus id, so only MQTT clients see it.

Check it, then run it:

```bash
elk --check broker.scm
elk broker.scm
```

## Read, follow and write

Any MQTT client works. With the mosquitto tools:

```bash
mosquitto_sub -h 127.0.0.1 -u operator -P s3cret -t 'boiler/#' -v
mosquitto_pub -h 127.0.0.1 -u operator -P s3cret -t boiler/setpoint -m 75
```

The subscriber gets the current value of every point at once, as a retained message, and then every change: the ramp, the write you just made, and a Modbus client writing holding register 2 of unit 1 on port 1502. The publish writes the point as a Modbus client writing 75 would. A point whose `access` is `read-only` or `private`, or driven by a machine, or given a value outside its range, refuses it. MQTT 3.1.1 cannot say no, so the publish is acknowledged all the same and counted in [`elk_mqtt_writes_total`](observability/metrics/elk-mqtt-writes-total.md) with the reason. Send `true` or `false` to a bool point and the digits of a number to a numeric one.

## Faults, health and metrics

- The [faults](explanation/faults.md) of a device act on the MQTT side too: `drop`, `error` and `sensor-disconnect` suppress a publish, `delay` holds it, `corrupt` flips its last byte. The faults of the endpoint act on every packet.
- `elk --health --endpoint broker broker.scm` connects as a client with the login of the endpoint and exits 0 when the broker answers.
- `/metrics` of an endpoint with an `(http ...)` form lists the `elk_mqtt_` series: clients, packets by type, publishes, writes by result and what a fault suppressed.

## From a program

The same broker is one endpoint in [C](library/library-mqtt-serve.md) or [Python](python/python-mqtt-serve.md), and the elk MQTT client of [C](library/library-mqtt-client.md) and [Python](python/python-mqtt-client.md) tests it from code.
