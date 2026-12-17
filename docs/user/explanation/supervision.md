# Supervision and health

In this chapter we look at how elk keeps track of its own connections: which question each tool answers, what the states mean, and what a test can do with them. We also say plainly what elk does not do yet, so you do not look for it.

By supervision we mean one idea: the context knows, for every endpoint and every remote, whether it is working, and one broken link does not stop the others. A test that pulls the cable of one remote leaves the other endpoints serving.

## Three questions, three tools

"Is elk healthy?" is really three questions, and each has its own answer.

| Question | Tool |
|---|---|
| Is the process alive and accepting requests? | `/healthz` and `/readyz` on the [HTTP endpoint](../observability/http-endpoint.md), `elk_ready`, or [`elk --health`](../deployment/health-check.md) |
| Is this endpoint or this remote working? | `elk_health()` in C, `Context.health()` in Python |
| Did the last request to a PLC get a reply? | `(remote-ok? "NAME")` in a config, the `elk_remote_up` metric |

The first is for an orchestrator that decides whether to restart a container. The second is for a program that embeds elk and wants to know which link is down. The third is for a simulated device that wants to show the state of its PLC to the system under test; the [PLC how-to](../howto/test-a-plc.md) builds one.

## The four states

Each endpoint and each remote is in one of four states:

| State | An endpoint | A remote |
|---|---|---|
| `starting` | | nothing seen yet: it was not asked anything, or the broker was not reached |
| `up` | it serves | its last request got a reply, or the broker accepted the session |
| `down` | it was closed by a [restart fault](../config/endpoint/fault-restart.md) and has not reopened | its last request failed, or the broker connection was lost |
| `stopped` | it was stopped | |

Alongside the state, elk reports how long the object has been in it (`since_ms`), how many times it changed (`changes`) and, when it is down or stopped, why (`detail`).

A remote starts in `starting` and stays there until it is asked something, because nothing has failed and nothing has been answered. This is why a freshly loaded config shows its remotes as `starting` and not `up`: elk does not claim a link works before it has used it.

## Reading the health

In Python, `health()` returns a list: endpoints first, then remotes, each in creation order. Here is a context with two endpoints and a remote nobody has asked anything yet, read before and after one endpoint is stopped:

```python
with elk.Context() as ctx:
    ...
    a = ctx.serve(elk.EndpointOptions(port=15031, name="pumps")).start()
    b = ctx.serve(elk.EndpointOptions(port=15032, name="meters")).start()
    for h in ctx.health():
        print("%-8s %-7s %-8s %5d ms  changes=%d %s"
              % (h.kind, h.name, h.state.name.lower(), h.since_ms, h.changes, h.detail))
    a.stop()
```

```text
endpoint pumps   up          32 ms  changes=1
endpoint meters  up          21 ms  changes=1
remote   plc     starting    32 ms  changes=0
```

After `a.stop()` the same loop prints:

```text
endpoint pumps   stopped    105 ms  changes=2 stopped
endpoint meters  up         136 ms  changes=1
remote   plc     starting   147 ms  changes=0
```

`pumps` is `stopped` and the other two did not move. The C call is the same shape; the [remotes page](../library/library-remotes.md#health-of-endpoints-and-remotes) has the loop.

If you would rather be told than ask, install a state hook: `elk_set_state_hook()` in C, `Context.set_state_hook()` in Python. It is called for every change of every endpoint and remote, with the state it left, the state it entered and the reason.

The numbers are a snapshot. The state is noted on every step of the context and when you call, so a change shorter than one step can be missed. Call again for a fresh one.

## How one failure stays small

Two rules keep a failure from spreading.

**Nothing sleeps.** An endpoint that is down for a while, for example after a restart fault with `delay-ms 3000`, does not block the loop. The wait is part of the loop's deadline, so the other endpoints keep answering while it is down.

**A remote never blocks a server.** Requests to a PLC are queued, sent one at a time and completed on later steps of the loop. A PLC that does not answer makes its own remote go `down`, and a client of the simulated device gets its answer from the point as it is. See [endpoints and remotes](endpoints-and-remotes.md).

This is also why a test of a failing link is cheap to write: break the one link, read its state, and check that the rest still serve.

## What is not there yet

Supervision is partial today. These are open, so plan around them:

- elk restarts one endpoint on request (`elk_endpoint_restart()`, `Endpoint.restart()`), but does not reconnect one remote yet. You can remove a remote (`elk_remove_remote()`).
- The state of a remote is on `/metrics` ([`elk_remote_state`](../observability/metrics/elk-remote-state.md)) and in the [control API](../observability/api/api-list-remotes.md). The state of an endpoint is there too (`elk_endpoint_state`, [`GET /api/endpoints`](../observability/api/api-list-endpoints.md)). The [web UI](../observability/web-ui.md) overview shows both.

The [roadmap](https://github.com/BolvicBolvicovic/elk/blob/main/docs/dev/roadmap.md) tracks them.

## Where next

Supervision builds on endpoints and remotes. The pages below cover the probe a container runs, how to break a link on purpose, and the calls for remotes in C and Python.

- [Endpoints and remotes](endpoints-and-remotes.md)
- [Health check](../deployment/health-check.md): the probe for a container
- [Faults](faults.md): how to break a link on purpose
- [Remotes from C](../library/library-remotes.md) and [from Python](../python/python-remotes.md)
