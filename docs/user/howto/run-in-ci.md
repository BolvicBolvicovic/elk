# Run elk in CI

In this guide we make a pipeline start a simulated device, wait until it answers, run tests against it, and stop it. We do it three ways, and you pick the one that fits your test code: a background process, a container, or the library inside the test.

All three share one rule: a test must never start before the server answers. elk gives us a command for that, so we use it instead of a fixed `sleep`.

## Check the config first

Before any server runs, validate the files. `elk --check` opens no socket, prints nothing when the config is valid and exits 1 with the error otherwise:

```bash
for config in configs/*.scm; do ./elk --check "$config"; done
```

This is the cheapest job in the pipeline, and it catches a typo in a point name or a transport before a test fails for a confusing reason.

## Way 1: a background process

Use this when your tests are a script or a program in any language, and the runner can build or download the `elk` binary.

```bash
make -j"$(nproc)"                    # builds ./elk
./elk configs/plant.scm &            # the simulated device, in the background
ELK_PID=$!

# wait up to 5 s until the server answers
for i in $(seq 1 50); do
  ./elk --health configs/plant.scm 2>/dev/null && break
  sleep 0.1
done
./elk --health configs/plant.scm || { echo "elk did not start"; exit 1; }

./run-my-tests                       # talks to the port in plant.scm

kill "$ELK_PID"
```

`elk --health CONFIG` sends one real Modbus request to the first device and exits 0 when it is answered, 1 otherwise. A refused connection prints `unhealthy: connect 127.0.0.1:15021: Connection refused` on stderr, which is the normal answer while the server starts. [Health check](../deployment/health-check.md) lists what it asks and what it cannot see.

When your tests fail, you still want elk to stop. In a shell script, add `trap 'kill $ELK_PID' EXIT` after starting it.

## Way 2: a container

Use this when the runner already starts services as containers. Build the image from the repository (see [Docker](../deployment/docker.md)) and run it with your config:

```bash
docker build -t elk:ci .
docker run -d --name plant -p 127.0.0.1:1502:1502 \
  -v "$PWD/configs/plant.scm:/etc/elk/elk.scm:ro" elk:ci
until [ "$(docker inspect -f '{{.State.Health.Status}}' plant)" = healthy ]; do sleep 1; done
./run-my-tests
docker rm -f plant
```

The image has a health check built in, so `docker inspect` reports `healthy` when the server answers. Remember that a config inside a container must bind `0.0.0.0` (see [Docker](../deployment/docker.md)), and that the mounted file must be readable by UID 10001.

## Way 3: the library inside the test

Use this when your tests are in Python or C. Nothing is started from outside: the test builds the devices, serves them on a free port and stops them when it finishes. There is no health check to wait for, because the endpoint is ready when `start()` returns, and no port clash when tests run in parallel.

```python
desc = elk.BuildDesc(
    devices=[elk.BuildDevice(name="plant", ids=1, endpoints=["ep"], points=[
        {"name": "level", "type": "f32", "value": 2.0, "modbus": ("input", 0), "unit": "m"},
    ])],
    endpoints=[elk.EndpointOptions(name="ep", port=0)],
)
with elk.Context.build(desc) as ctx:
    with ctx.endpoints[0].start() as endpoint:
        run_my_code(port=endpoint.port)     # the port the system picked
```

[Testing with elk in Python](../python/python-testing.md) turns this into a fixture, with simulated time under the test's control. In C, [serve](../library/library-serve.md) does the same with @ref elk_endpoint_options_t "elk_endpoint_options_t" and a port of 0.

## Things to know

- **Ports.** A config has fixed ports, so two jobs on one runner cannot start the same config. Use a different port per job, or Way 3.
- **Loopback.** elk binds `127.0.0.1` unless the config says otherwise, which is what a test on the same runner wants.
- **Logs.** `./elk -v` logs every request and `--log-format json` makes the log one object per line. Upload the log as a build artifact when a run fails. See [logs](../observability/logs.md).
- **Faults.** To test how your code reacts to a slow or broken device, inject a fault from the test through the [control API](../observability/api/control-api.md) with `(control on)` in the endpoint, or declare it in the config.
- **Exit status.** elk stops cleanly on `SIGTERM` and `SIGINT` and exits 0.

## Where next

You can now start a simulated device in a pipeline, wait for it and stop it. The pages below build a pair of devices to start this way, and run several containers together.

- [Test a PLC program against a simulated plant](test-a-plc.md) builds a pair of devices you can start the same way.
- [Run elk in Docker Compose](../deployment/docker-compose.md) starts several containers together.
