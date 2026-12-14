# Get started

Let's build elk, start a simulated device, read a value from it and then change the device. It takes about five minutes.

You describe a device in a small text file. A config file is a short list of entries, each a keyword with its values in parentheses,
nested where it helps. The syntax is inspired by Scheme, but it is plain data: there is no code to
write, only settings to fill in. elk then pretends to be that device. A device is a set of named points
that does not depend on a protocol; today elk can serve it over Modbus, on the network or on a serial
line, and publish it to an MQTT broker. You point your SCADA, PLC, gateway or test script at it.

This page is the Modbus route: the profile, the client in step 3 and the `(modbus ...)` addresses in the
config are Modbus, over Modbus TCP because it needs nothing but elk itself. The
[MQTT guide](mqtt-publish.md) does the same with a broker.

## 1. Build it

You need a C compiler, `make`, and (for TLS) the OpenSSL development files. The `vlib/` directory is a
git submodule, so clone with `--recurse-submodules`:

```bash
git clone --recurse-submodules https://github.com/BolvicBolvicovic/elk.git
cd elk
make -j$(nproc)        # builds ./elk
```

If you cloned without the submodule, run `git submodule update --init` (`make` stops with a clear
error otherwise). Without OpenSSL, `make WITH_TLS=0` builds everything except TLS. See
[Build from source](building.md) for all options.

On Windows, see [Running elk on Windows](windows/windows-route.md). To skip the build, use the
[Docker image](deployment/docker.md).

## 2. Run a profile

A profile is a ready-made config for one kind of device. Start the smallest one:

```bash
./elk profiles/minimal.scm
```

It serves Modbus TCP on `127.0.0.1:1502`. Leave it running.

## 3. Read a value (Modbus)

In another terminal, use the small Modbus client that ships with elk:

```bash
./tools/modbus_probe.py holding 0 2    # -> [42, <a value that moves>]
```

Holding register 0 always returns 42; register 1 counts 0, 10, 20 ... 100 and starts again, one step
per second. Run the command again and the second value changes.

`tools/modbus_probe.py` is a small Modbus TCP client. Any Modbus TCP client works too: point it at
`127.0.0.1:1502`, unit id 1. The other Modbus transports (RTU, ASCII and UDP) need a client that speaks their framing.

## 4. Change the config

Create `my-device.scm`:

```scheme
(endpoint "tcp" (transport tcp) (port 1502))

(device "my-first-device"
  (id (modbus 1))
  (point "constant" (id (modbus (holding 0))) readable writable (static 42))                                            ; never changes
  (point "counter" (id (modbus (holding 1))) readable writable
         (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap)))                                           ; counts up
  (point "temperature" (id (modbus (input 0))) readable (type float32) (static 21.5))                                   ; two registers
  (point "switch" (id (modbus (coil 0))) readable writable (static 1)))
```

Check it without starting the server:

```bash
./elk --check=verbose my-device.scm
```

`--check=verbose` prints the summary a normal start prints (the transport, the devices, the point counts and the faults) and checks the endpoint settings, including TLS files, without opening any socket. Plain `--check` prints nothing unless the file is wrong.

```text
[tcp] 1 device on 127.0.0.1:1502
  unit 1   my-first-device                  coils 1, discrete 0, input 1, holding 2, fault: none
config OK
```

Now run it and read the new points:

```bash
./elk my-device.scm

# in the other terminal:
./tools/modbus_probe.py input 0 2 --as float32     # -> [21.5]
./tools/modbus_probe.py coil 0 1                   # -> [1]
./tools/modbus_probe.py write-reg 0 1234           # write a holding register
./tools/modbus_probe.py holding 0 1                # -> [1234]
```

Only the points you configure exist. A Modbus client that reads any other address gets exception 02.

## Where to go next

You have built elk, served a device, read it with a client and described a device of your own. What you do next depends on what you want from elk:

- Follow the [pumping station tutorial](tutorial/tutorial-start.md): a full simulated device with behaviours, a
  machine, faults, the web UI and the control API.
- Read how the pieces fit: [devices and points](explanation/devices-and-points.md), [endpoints and remotes](explanation/endpoints-and-remotes.md).
- Publish the same device to a broker: [Publish a device to MQTT](mqtt-publish.md).
- Copy a [profile](profiles/using-profiles.md) that is close to your device, or
  [import a register map](import/import-overview.md).
- Add behaviour and faults: the [config reference](config/format.md).
- Serve another transport: [Transports](transports/transports.md).
- Run it in an automated test setup or a container: [Docker](deployment/docker.md), [Python](python/python-start.md).
- Look at what a client sends: [Logs](observability/logs.md), or run `./elk -v my-device.scm`.
- Something not working? [When something does not work](troubleshooting.md) lists the messages you are most likely to meet.
- Want to know when things happen? [How elk runs](explanation/how-elk-runs.md) explains the loop behind it.
