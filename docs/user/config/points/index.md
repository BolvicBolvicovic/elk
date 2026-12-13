# Point keys

A point is one named signal of a device. Each protocol elk speaks gives it an id of its own: for Modbus, a place in one of the four tables with
`(modbus (coil|discrete|input|holding ADDRESS))`; for MQTT, a topic with `(mqtt "/topic")`. These pages cover the `(point ...)` form and the
keys that describe how the value is laid out in registers. How a value changes over time is covered
by [behaviours](../behaviours/index.md). Type in the box to narrow the list.
