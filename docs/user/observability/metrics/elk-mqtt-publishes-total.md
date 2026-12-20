# `elk_mqtt_publishes_total`

PUBLISH packets of a broker endpoint, by direction.

## Syntax

```text
elk_mqtt_publishes_total{direction="received"}
```

## Valid in

- `counter`
- only on an endpoint with MQTT framing

## Behaviour

- `received` counts what clients publish (writes to a point or a topic that is no point), `sent` the publishes built for subscribers, the retained ones after a SUBSCRIBE included.

## Examples

```text
elk_mqtt_publishes_total{direction="received"} 4
elk_mqtt_publishes_total{direction="sent"} 120
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
