#!/usr/bin/env python3
"""Serves a device inside an asyncio event loop and talks to it with AsyncClient.

No background thread: Endpoint.serve() steps the endpoint on the loop, woken by the readiness of the
endpoint's sockets, next to the other tasks of the program (here a ticker that moves a value and a
client that reads it). Exit status 0 means every check passed.

From a checkout:  make python && PYTHONPATH=python python3 examples/python/asyncio_endpoint.py
"""
import asyncio
import sys

import elk


async def main() -> int:
    failures = 0

    def check(what, got, want):
        nonlocal failures
        ok = got == want
        failures += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {what}: {got!r}" + ("" if ok else f" (wanted {want!r})"))

    with elk.Context() as ctx:
        dev = ctx.add_device(1, "async-station")
        reads = []

        # Point callbacks run on the loop's thread, inside the endpoint step.
        dev.add_point("holding", 0, "u16", 100, on_read=lambda access: reads.append(("read", access.address)))
        dev.add_point("holding", 1, "u16", 0, on_write=lambda access: reads.append(("write", access.address)))
        dev.add_endpoint("ep")

        endpoint = ctx.serve(port=0, name="ep")
        port = endpoint.port
        async with endpoint.running():
            async def ticker():
                for n in range(1, 4):
                    dev.set_value("holding-0", 100 + n)                   # the host side, in the loop
                    await asyncio.sleep(0.05)

            async with elk.AsyncClient(port=port) as plc:
                await asyncio.gather(ticker(), plc.write("holding", 1, "u16", 7))
                check("write seen by the host", dev.get_value("holding-1"), 7)
                check("value the ticker left", await plc.read("holding", 0, "u16", count=2), [103, 7])
                try:
                    await plc.read("holding", 5000, "u16", count=1)
                except elk.ModbusException as exc:
                    check("undefined address", exc.code, 2)
        check("the callbacks saw the write and the read", reads, [("write", 1), ("read", 0)])

        # Two endpoints of one context, driven by one coroutine; the device lists both ids.
        dev.add_endpoint("tcp")
        dev.add_endpoint("udp")
        tcp = ctx.serve(port=0, name="tcp").port
        udp = ctx.serve(transport="udp", port=0, name="udp").port
        task = asyncio.create_task(ctx.serve_all())
        async with elk.AsyncClient(port=tcp) as a, elk.AsyncClient(transport="udp", port=udp) as b:
            check("tcp and udp", await asyncio.gather(a.read("holding", 1, "u16", count=1),
                                                      b.read("holding", 1, "u16", count=1)), [[7], [7]])
        task.cancel()
        try:
            await task
        except asyncio.CancelledError:
            pass
    return failures


if __name__ == "__main__":
    sys.exit(1 if asyncio.run(main()) else 0)
