# `elk_mqtt_writes_total`

What became of the PUBLISH packets that clients sent to a broker endpoint.

## Syntax

```text
elk_mqtt_writes_total{result="ok"}
```

## Valid in

- `counter`
- only on an endpoint with MQTT framing

## Behaviour

- `result` is `ok` (the point was written), `not_writable` (the point's `access` is `read-only` or `private`, or it is in a read-only table), `machine` (a machine drives the point), `out_of_range`, `bad_payload` (not a value of the point's type), `unknown_topic` (no point has the topic: nothing is relayed) or `vetoed` (the access hook of the device refused).
- MQTT 3.1.1 cannot refuse a publish, so every one is acknowledged at QoS 1 and 2 whatever its result; this counter is where a refusal shows.

## Examples

```text
elk_mqtt_writes_total{result="ok"} 3
elk_mqtt_writes_total{result="not_writable"} 1
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
