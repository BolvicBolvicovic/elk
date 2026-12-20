# `elk_mqtt_packets_total`

MQTT control packets of a broker endpoint, by type and direction.

## Syntax

```text
elk_mqtt_packets_total{type="publish",direction="received"}
```

## Valid in

- `counter`
- only on an endpoint with MQTT framing

## Behaviour

- `type` is `connect`, `connack`, `publish`, `puback`, `pubrec`, `pubrel`, `pubcomp`, `subscribe`, `suback`, `unsubscribe`, `unsuback`, `pingreq`, `pingresp` or `disconnect`; `direction` is `received` or `sent`.
- A packet counts when the broker has parsed it (received) or queued it (sent), after the [frame hook](../../library/library-lifetimes.md) saw it.

## Examples

```text
elk_mqtt_packets_total{type="connect",direction="received"} 3
elk_mqtt_packets_total{type="connack",direction="sent"} 3
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
