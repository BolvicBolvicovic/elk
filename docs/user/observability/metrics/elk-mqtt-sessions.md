# `elk_mqtt_sessions`

Clients connected to an MQTT broker endpoint.

## Syntax

```text
elk_mqtt_sessions
```

## Valid in

- `gauge`
- only on an endpoint with MQTT framing

## Behaviour

- The clients whose CONNECT was accepted and that are still connected.
- Only an endpoint with MQTT framing (a [broker](../../library/library-mqtt-serve.md)) has the `elk_mqtt_` series; it has no `elk_requests_total` or per-device series.

## Examples

```text
elk_mqtt_sessions 2
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
