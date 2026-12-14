# Faults

Real devices fail: they answer late, answer wrongly, or stop answering. A fault lets elk do the same on purpose, so you can see what your client does when it happens.

## What a fault is

A fault is a rule on a device. When the rule fires, elk damages the answer in a chosen way. The built-in kinds are:

| Kind | What the client sees |
|---|---|
| `delay` | the answer arrives late |
| `drop` | no answer at all |
| `error` | a protocol error instead of the value |
| `corrupt` | a damaged answer |
| `disconnect` | the connection closes |
| `restart` | the answer arrives, then the device restarts |
| `sensor-disconnect` | reads of sensor values fail |

```scheme
(endpoint "pumps" (transport tcp) (port 1502))

(device "pump"
  (id (modbus 1))
  (point "flow" (id (modbus (holding 0))) (static 42) readable)
  (fault (kind delay) (delay-ms 1500) (percent 30)))
```

With this config, three answers in ten come 1.5 seconds late.

## When a fault fires

A fault fires in one of two ways, and a fault uses only one of them. With `percent`, each request has that chance of being hit. With a `schedule`, the fault fires in steps you list: after so many milliseconds, so many times. Chance suits a flaky link; a schedule suits a test that must break at a known moment.

A device can have several faults, but only one per kind.

## One idea, several protocols

The word "fault" is protocol-neutral, but the effect is not. An `error` fault on Modbus becomes an exception response, by default exception 04. MQTT 3.1.1 has no error code for a publish, so the same fault simply suppresses the message. The table in the [MQTT remote reference](../config/remote/mqtt.md) lists each kind. For the Modbus effects, see [faults on the wire](../modbus/fault-effects.md).

A built-in fault only damages the answer. The request still ran, and any write it made stays.

## Faults on endpoints

An endpoint can have faults too: `delay`, `drop`, `disconnect`, `corrupt` and `restart`. They hit the line, not one device, so they affect every device the endpoint serves.

## Beyond the built-ins

When none of the kinds fits, a config can define up to four named **custom** faults, and a C or Python program can supply its own handler that runs before the request is processed. See the [config reference](../config/faults/index.md) for both.

## Where next

Faults only make sense next to the device they act on. The tutorial step shows how to set them, and the page on devices explains what they change.

- [Devices and points](devices-and-points.md)
- [Tutorial, step 5: break it on purpose](../tutorial/tutorial-faults.md)
