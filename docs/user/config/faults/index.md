# Fault keys

Faults make a device misbehave on purpose: late, silent, wrong or gone. A device can have several
`(fault ...)` forms, one per kind. Type in the box to narrow the list.

These are device faults. To damage every reply of an endpoint instead, whatever device answers, use
an [endpoint fault](../endpoint/fault.md): the same `(fault ...)` form, written in `(endpoint ...)`.

A [custom fault](custom.md) runs statements of your own before the request is processed.

From C and Python: every kind and option has a field of `elk_fault_t` and an argument of
`Device.set_fault()`; see [faults in C](../../library/library-device.md#faults) and [in Python](../../library/library-device.md#faults).
