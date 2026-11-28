# Behaviour keys

A point's behaviour decides what value a client reads: a fixed number, a ramp, a sine wave, a lag, a wall-clock field, or
one of those with noise and aging on top. A point has at most one of `static`, `ramp`, `sine`, `lag`
and `clock`. Type in the box to narrow the list.

From C and Python: ramp, sine, lag, noise, degradation and clock are fields of `mogbus_point_t` and
arguments of `Device.add_point()`; see [behaviours in C](../../library/library-device.md#behaviours) and
[in Python](../../python/python-device.md#sine-lag-noise-and-degradation).
