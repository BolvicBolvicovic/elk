# Using elk in an asyncio program

> **Summary:** Serve a simulated device inside your own event loop with `await endpoint.serve()` (no background thread) and talk to any Modbus endpoint with `AsyncClient`, next to pymodbus-style async code.

In this chapter we use elk from a program that already runs an asyncio event loop. The threaded `Endpoint.start()` of [serving from Python](../library/library-serve.md) does not plug into an event loop, so elk has an asyncio form of both sides:

- \ref elk::core::Endpoint::serve "Endpoint.serve()" steps the endpoint on the loop.
- \ref elk::core::AsyncClient "AsyncClient" is a \ref elk::core::Client "Client" whose calls are coroutines.

The threaded mode is unchanged, and stays the simplest choice for tests that do not use asyncio.

## Serving in the loop

```python
import asyncio, elk

async def main():
    with elk.Context() as ctx:
        dev = ctx.add_device(1, "station")
        dev.add_point("holding", 0, "u16", 1234)
        dev.add_endpoint("main")                            # the endpoint "main" serves this device
        async with ctx.serve(name="main", port=0).running() as endpoint:   # a task of this loop
            async with elk.AsyncClient(port=endpoint.port) as plc:
                print(await plc.read("holding", 0, "u16", count=1))   # [1234]
            dev.set_value("holding-0", 99)                 # host calls work as usual

asyncio.run(main())
```

An endpoint serves only the devices that list its id with \ref elk::core::Device::add_endpoint "Device.add_endpoint()". `port=0` picks a free port that \ref elk::core::Endpoint::port "Endpoint.port" reports.

\ref elk::core::Endpoint::running "Endpoint.running()" starts \ref elk::core::Endpoint::serve "serve()" as a task. On exit it cancels the task, runs a final step and closes the endpoint, like `with endpoint:` does for a threaded one. To manage the task ourselves:

```python
endpoint = ctx.serve(name="main", port=1502)
task = asyncio.create_task(endpoint.serve())    # returns 0 when the endpoint stops, 1 on a poll error
...
endpoint.stop()                                 # from the loop, a hook or another thread: wakes the task
await task
endpoint.close()
```

Everything runs on the loop's thread, with no helper thread. A few details follow:

- Between steps the coroutine waits with the loop's own `add_reader()` and `add_writer()` on the descriptors the library reports (`elk_poll_fds()`, see [the C side](../library/library-serve.md#driving-the-context-from-your-own-event-loop)). Those are listeners, client connections, UDP or serial descriptors and the HTTP endpoint. An idle endpoint costs no CPU, and a request is answered as soon as it arrives. Delayed responses, idle timeouts and RTU timing are honoured through the deadline the library reports.
- A COM port on Windows is the exception: the loop cannot watch it, so the coroutine steps about every millisecond while one is open.
- Hooks (`set_access_hook()`, `set_written_hook()`, frame and connection hooks), point callbacks and function callbacks run on the loop's thread inside the step, as they run on the endpoint thread in the threaded mode. A slow hook or callback delays the loop and every client, so we keep them short. An exception in one is printed with its traceback and answered as its documentation says, exactly as in the threaded mode, and serving goes on.
- Host calls such as `set_value()` may be made from coroutines, from other tasks or from other threads. The context lock still serializes them with the steps.
- Where the loop cannot watch descriptors, `serve()` falls back to stepping at most every `poll_interval` seconds (5 ms by default). That happens with the Windows `ProactorEventLoop`, or with a descriptor that epoll refuses, such as a regular file in `rtu-fd`. The fallback is correct, but it wakes up more often.

An endpoint is driven by one of `start()`, `run()`, `serve()` or our own `step()` calls. Asking for a second way raises `ElkError`.

## Cancellation and errors

Cancelling the task (or leaving `running()`) stops the endpoint, runs a final step so open connections are closed, and then raises `asyncio.CancelledError` as usual.

`serve()` does not close the transport. We call `Endpoint.close()` (what `running()` does) to free the port.

`serve()` also returns when something else ends the endpoint: `stop()`, a finished byte stream or a poll error (result 1).

## Several endpoints

\ref elk::core::Context::serve_all "Context.serve_all()" drives every endpoint of a context with one wait (the Python form of `elk_run()`), and returns when all have stopped. With no endpoint it keeps stepping the context until the task is cancelled. Devices tick and remotes are served in the same loop:

```python
dev.add_endpoint("tcp")
dev.add_endpoint("udp")
ctx.serve(name="tcp", port=1502)
ctx.serve(name="udp", link="udp", port=1502)
task = asyncio.create_task(ctx.serve_all())
```

Endpoints of different contexts are separate tasks, each with its own `serve()` or `running()`.

## AsyncClient

\ref elk::core::AsyncClient "AsyncClient" has the constructor and the methods of `Client`, as coroutines. It works against any endpoint: an elk endpoint in the loop or on a thread, the `elk` binary or a real device.

```python
async with elk.AsyncClient(address="127.0.0.1", port=1502, unit=1) as c:
    regs, coils = await asyncio.gather(c.read("holding", 0, "u16", count=4), c.read("coil", 0, "bool", count=8))
    await c.write("holding", 10, "u16", 500)
```

The C client blocks, so every AsyncClient owns one worker thread and runs each call on it. This has five consequences:

- The event loop never blocks.
- The calls of one AsyncClient run one at a time, in the order they were made, even when we start them together with `gather()`. We use several AsyncClients to talk in parallel.
- Cancelling an awaiting task abandons the wait but not the request. It completes on the worker thread, and later calls queue behind it.
- `await close()` (or `async with`) waits for the calls in flight, closes the connection and ends the thread.
- Errors are those of `Client`: `ModbusException` with the exception code, and `ElkError` with a `Status`.

## Example

[examples/python/asyncio_endpoint.py](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/asyncio_endpoint.py) serves a device in the loop next to a ticker task that moves a value. It reads the value with an `AsyncClient`, installs point callbacks and serves a TCP and a UDP endpoint with `serve_all()`. `make python-examples` runs it.

## Where next

asyncio changes who runs the loop, not what the station does. The server page shows the threaded endpoint, the client page the synchronous client, and the C chapter the loop you drive yourself.

- [Serving from C and Python](../library/library-serve.md) for the threaded endpoint.
- [Talking to a Modbus endpoint from Python](../library/library-client.md) for the synchronous client.
- [Driving the context from your own event loop](../library/library-serve.md#driving-the-context-from-your-own-event-loop) for the C calls under it.
- \ref core.py "Python API reference"
