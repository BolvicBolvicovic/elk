# Glossary

The words this documentation uses for the same thing every time, in alphabetical order. When a page
introduces one of them it shows it in *italics*, and the name here is the one to use in your own
configs, programs and bug reports.

- **Action**: A few statements attached to a point that run when a client reads or writes it, for example to write the value on to a real PLC. Actions live in a config; a C or Python program uses a point callback instead. See [point actions](config/actions/index.md).
- **Behaviour**: What decides the value of a point at each moment: a fixed value (`static`), a `ramp`, a `sine`, a `lag` towards another value or a `clock` field, optionally with `noise` and `degradation` on top. See [behaviours](config/behaviours/index.md).
- **Binding**: The link between an endpoint and a device: a device lists the endpoints that serve it. A device that lists none is simulated but not served. See [endpoints and remotes](explanation/endpoints-and-remotes.md).
- **Config**: The text file that describes a simulation: its endpoints, remotes and devices. It is read as data and never run. See [the config format](config/format.md).
- **Context**: The object that owns everything a C or Python program creates (devices, endpoints, remotes, memory) and drives it all from one loop. The `elk` program makes one for you. See [embedding elk in C](library/library-start.md) and [from Python](library/library-start.md).
- **Device**: The thing elk pretends to be: a pump station, a boiler, a meter. A device has a name, an id for each protocol that reaches it, and points. See [devices and points](explanation/devices-and-points.md).
- **Endpoint**: A place where clients connect to elk: one transport, one address or serial line, its options and its faults. An endpoint waits; a remote dials. See [endpoints and remotes](explanation/endpoints-and-remotes.md).
- **Fault**: A rule that damages answers on purpose (late, missing, wrong, or a lost connection) so that you can see what your client does. See [faults](explanation/faults.md).
- **Hook**: A function of your own program that elk calls on a client request, in C or Python. A config has [point actions](config/actions/index.md) instead. See [hooks in C](library/library-hooks.md) and [in Python](library/library-hooks.md).
- **Host**: The program that embeds elk through its C or Python API, as opposed to the `elk` program. "Host side" means what such a program does itself, such as moving a value with `set_value`.
- **Id**: The address of a device or a point in one protocol: a unit id and a register for Modbus, a topic for MQTT. A device or a point carries one id for each protocol that should reach it. See [the device id](config/device/id.md).
- **Machine**: A small state machine written in a config that drives points over time: a pump that starts and stops, a tank that fills. See [machines](config/machines/index.md).
- **Note**: A short description attached to a point. It is shown next to the value by the terminal UI, the web UI and the control API. Put the detail there instead of in a comment.
- **Point**: One named signal of a device: the level of a tank, a switch. A point has a value, a type, a behaviour and, for each protocol, an optional id. See [points](config/points/index.md).
- **Profile**: A ready-made config for one kind of device that you can run as it is or copy. See [using profiles](profiles/using-profiles.md).
- **Protocol**: What a client and elk say to each other: Modbus, MQTT. A protocol decides how a point is found and how an error looks. See [transports](transports/transports.md) for the carriers.
- **Remote**: A connection elk opens itself, to a real PLC or to an MQTT broker. See [endpoints and remotes](explanation/endpoints-and-remotes.md).
- **Seed**: The number that makes the random parts of a run (noise, percentage faults) repeat exactly. See [`seed`](config/endpoint/seed.md).
- **Step**: One pass of the loop that drives a context: devices compute their values, every endpoint accepts connections and answers requests, remotes do their work. A program that calls `elk_step()` or `Endpoint.step()` decides when it happens.
- **Transport**: How bytes travel between a client and an endpoint: TCP, UDP or a serial line, optionally with TLS. See [transports](transports/transports.md).
