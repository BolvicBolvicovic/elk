# How elk runs

When you test something against a simulation, you want to know when things happen: when a ramp moves,
when a machine changes state, when a fault fires. This page explains the one loop behind all of it, so
that you can predict a run and repeat it.

## One loop drives everything

elk does not start a thread for each device or each connection. A *context* holds the devices, the
endpoints and the remotes, and one loop moves them all forward. Each pass of that loop is a *step*, and
a step does three things in order:

1. It moves every device to the current time. A ramp computes its value, a machine runs the transitions that are due, a lag takes its next step.
2. It polls every live endpoint once: it accepts connections, reads the requests that arrived, answers them and writes what is ready.
3. It serves the remotes, so a broker connection or a PLC call makes progress, and redraws the terminal UI if it is on.

The `elk` program runs steps until you press Ctrl-C. A program that embeds elk chooses: `elk_run()`
(Python `Endpoint.run()`, or `Context.serve_all()` under asyncio) runs the loop for you, and `elk_step()` runs one
step so that your own loop can do its own work in between. A step waits for I/O at most 10 ms when the
context has devices, so a device keeps ticking even when nobody is asking.

> **Note:** `elk_endpoint_step()` polls one endpoint and does not tick the devices of a context by
> itself. A device moves when a request arrives and when your program reads or writes one of its
> values, which is enough for ramps and sine waves, because they are computed from the time. Call
> `elk_step()` when a machine must advance without a request.

## What happens to one request

When a request arrives, the endpoint finds the device it is for, and then:

1. The device is moved to the current time, so the value a client reads is the value *now*.
2. The request is checked and served: an address that no point owns, a read of a point that is not `readable` and a write to a point that is not `writable` all fail here.
3. Hooks and point actions run, in the order the [hooks](../library/library-hooks.md) page describes.
4. After the request was processed, the fault rules of the device and of the endpoint decide whether to delay, drop, damage or answer with an error.
5. The answer is sent.

Because a value is computed from the time and not from the number of requests, the result does not
depend on how often a client polls.

## Time is the real time

Every device runs on the monotonic clock of the machine, in milliseconds since it started. A ramp that
climbs 5 units every 1000 ms is at the same value after ten seconds whether a client asked once or a
hundred times. Wall-clock points show the real date and time, so two runs differ there.

elk has no virtual clock yet: you cannot speed a run up or step it one millisecond at a time. A test
that must wait for a machine waits for real time, and the [roadmap](../../dev/roadmap.md) lists a
deterministic clock as work that is still open.

## Repeating a run

Two things make a run differ from the one before: random choices and timing. You control the first.

- The random parts of a run are noise, the faults that fire by `percent`, and the machine transitions with `(after-ms (random MIN MAX))`. They all draw from one generator that the [`seed`](../config/endpoint/seed.md) of the endpoint sets. The same seed gives the same sequence.
- Schedules (`after-ms` and `count` on a fault) and every behaviour except noise use no dice at all.
- Timing is real time, so a request can land a few milliseconds earlier or later in two runs. A test that needs exact repeats should assert on values that do not depend on the instant, or set the value from the host side with `set_value`.

## Threads

A context is safe to use from several threads. Every call that takes a context, a device or an endpoint
holds one lock for its duration, and a step releases it while it waits for I/O. A hook or a callback
runs on the thread that steps, with the lock held, so it may call back into the context but must be short.
Python's `Endpoint.start()` runs the steps on a background thread of its own, so your script can go on
and be the client of its own server.

## Next

Now that you know when things run, [Faults](faults.md) shows what elk can do to a request, and
[Machines and actions](machines-and-actions.md) shows how a config describes behaviour that depends on
other values. To drive the loop yourself, read [Embedding elk in C](../library/library-start.md) or
[Using elk from Python](../python/python-start.md).
