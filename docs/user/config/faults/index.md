# Fault keys

Faults make a device misbehave on purpose: late, silent, wrong or gone. A device can have several
`(fault ...)` forms, one per built-in kind, plus up to four [custom](custom.md) ones. Type in the box to narrow the list.

From C and Python: every kind and option has a field of `mogbus_fault_t` and an argument of
`Device.set_fault()`; see [faults in C](../../library/library-device.md#faults) and [in Python](../../python/python-device.md#faults).
