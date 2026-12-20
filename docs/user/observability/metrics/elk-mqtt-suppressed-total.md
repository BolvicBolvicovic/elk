# `elk_mqtt_suppressed_total`

Packets of a broker endpoint that a device fault suppressed.

## Syntax

```text
elk_mqtt_suppressed_total{reason="publish"}
```

## Valid in

- `counter`
- only on an endpoint with MQTT framing

## Behaviour

- `publish` counts the publishes that an `error`, `drop` or `sensor-disconnect` fault of the device suppressed; `acknowledgement` the PUBACK or PUBREC that an `error` or `drop` fault suppressed after the write was applied.
- Delays and corruption are not suppressions: see [`elk_device_faults_total`](elk-device-faults-total.md) for the faults of Modbus requests.

## Examples

```text
elk_mqtt_suppressed_total{reason="publish"} 0
elk_mqtt_suppressed_total{reason="acknowledgement"} 1
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
