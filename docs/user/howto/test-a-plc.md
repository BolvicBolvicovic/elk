# Test a PLC program against a simulated plant

In this guide we put elk on the other side of a real controller's wire. We build a simulated device that a program can talk to, and let that device call out to a PLC of its own. By the end, a write to the simulated device reaches the PLC, a read of it pulls a value from the PLC, and a point tells us whether the link is up.

You need two things we can run on one machine: the `elk` binary and a Modbus TCP server to stand in for the PLC. We use a second elk as that stand-in, so you can follow along without hardware. With a real controller, replace its address and the register numbers.

## Who connects to whom

Your program (a SCADA, a gateway, a test script) connects *to* elk, so elk needs an `endpoint`. The simulated device must connect *out* to the PLC, so elk needs a `remote`. [Endpoints and remotes](../explanation/endpoints-and-remotes.md) explains the difference; here we use both in one file.

## The stand-in PLC

Save this as `plc.scm`. It is a device with two holding registers: one the PLC would receive a command in, and one it would report a level from.

```scheme
(endpoint "plc" (transport tcp) (address "127.0.0.1") (port 15021))
(device "plc" (id (modbus 1))
  (point "valve-command" (id (modbus (holding 5))) readable writable (static 0)
    (note "what the real PLC would receive"))
  (point "tank-level" (id (modbus (holding 9))) readable writable (static 321)))
```

## The simulated device

Save this as `station.scm`. The `remote` form names the PLC. The two points forward to it with `remote-write` and `remote-read`.

```scheme
(endpoint "station" (transport tcp) (address "127.0.0.1") (port 15022))
(remote "plc" (address "127.0.0.1") (port 15021) (unit-id 1) (timeout-ms 300) (retries 1))

(device "valve-panel" (id (modbus 1))
  (point "valve-request" (id (modbus (holding 0))) readable writable (static 0)
    (note "percent open; forwarded to the PLC")
    (on-write (remote-write "plc" (holding 5) self)))
  (point "tank-level" (id (modbus (holding 1))) readable writable (static 0)
    (note "copy of the PLC's level, refreshed on every read")
    (on-read (remote-read "plc" (holding 9) (into self))))
  (point "link-ok" (id (modbus (coil 0))) readable (static #f)
    (note "true while the last request to the PLC got a reply")
    (on-read (set! self (remote-ok? "plc")))))
```

Three things are worth reading in it:

- `(on-write (remote-write "plc" (holding 5) self))` runs after a client writes `valve-request`. `self` is the value that was written, and it is sent to holding register 5 of the PLC.
- `(on-read (remote-read ... (into self)))` queues a read of the PLC and stores the answer in the point when it arrives.
- `(remote-ok? "plc")` is true while the last request got a reply. A point that returns it shows the link to your program.

Check both files, then start them in two terminals:

```bash
./elk --check plc.scm
./elk --check station.scm
./elk plc.scm
./elk station.scm
```

## Try it

From a third terminal, write the valve request to the simulated device and read the PLC's register:

```bash
./tools/modbus_probe.py --port 15022 write-reg 0 75
./tools/modbus_probe.py --port 15021 holding 5 1
```

```text
ok
[75]
```

The 75 we wrote to port 15022 is now in the PLC, on port 15021. Now read the level through the simulated device:

```bash
./tools/modbus_probe.py --port 15022 holding 1 1
./tools/modbus_probe.py --port 15022 holding 1 1
```

```text
[0]
[321]
```

The first read answers with the old value (0) and the second with the PLC's 321. This is how a remote read works: the request is queued, the reply is stored when it arrives on a later step of the loop, and the read that asked is answered at once with what the point holds. Programs that poll never notice, because the next poll gets the new value.

## Watch the link

Stop the stand-in PLC, then read `link-ok` twice:

```bash
./tools/modbus_probe.py --port 15022 coil 0 1
./tools/modbus_probe.py --port 15022 coil 0 1
```

```text
[1]
[0]
```

While the PLC answers, the point is true. Once a request times out (after its retries), it turns false. Your program can then show a comms-lost alarm or stop writing, which is the behaviour you wanted to test.

## Things to know

- A remote connects when it first has something to do, and reconnects after a failure. Nothing is connected when the file is loaded, so you can start the simulated device first.
- A write is queued and not awaited. If the queue is full, the request is dropped, counted and logged once.
- A holding value must be a number from -32768 to 65535 and a coil value a boolean. A value outside that fails the statement and the client gets exception 04.
- The remote's `address` must be an IP address, because a name would be resolved while the servers wait.
- `(unit N)` after a statement asks another unit behind the same connection, for example a gateway.
- A real PLC on a serial line is a `remote` with `(transport rtu-device)` and a `path`; see [remote](../config/remote/remote.md).

## Where next

You now have a simulated device that talks to a PLC and reports the state of the link. The pages below list the statements in full, run a pair like this in a pipeline, and let a machine act on the link.

- [remote-write](../config/remote/remote-write.md), [remote-read](../config/remote/remote-read.md) and [remote-ok?](../config/remote/remote-ok.md) list every option and error.
- [Run elk in CI](run-in-ci.md) shows how to run a pair like this in a pipeline.
- Machines can call a remote too, for example a pump that stops when the PLC stops answering. See [machines](../config/machines/index.md).
