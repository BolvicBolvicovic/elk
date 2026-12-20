# Testing with elk in Python

In this chapter we turn the station into a test fixture: a fresh simulated plant per test, simulated time under the test's control, with unittest or pytest.

The point of all this is to test *your* code, so the last step is to put the station in a fixture and write tests for the kind of code we ship. The example has two small functions standing in for it, a status screen and a setpoint raiser, in [`test_pump_station.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/test_pump_station.py).

## A fixture in one function

`running_station()` in the example does four things. It builds the device with its point callbacks, pins the inflow so every run has the same curve, serves on free loopback ports with the control API on, and closes everything on exit.

The process model is *not* ticking. A test moves simulated time by calling `process.tick()`, which makes tests fast and deterministic.

The function yields a `Station`, a small object that holds `ctx`, `dev`, `process`, `guards`, `endpoint` and the ports. It has two methods:

- `client()` returns a new `Client`.
- `http(method, path, body)` calls the runtime control API of [runtime control](../library/library-lifetimes.md#runtime-control).

The excerpt omits the lines that also attach the process to the guards' point callbacks and install the vendor function code of the [hooks](../library/library-hooks.md).

```python
@contextlib.contextmanager
def running_station():
    with elk.Context() as ctx:
        dev, guards = build_station(ctx)
        process = Process(dev)
        guards.process = process
        dev.set_value("inflow", 40.0)        # no ramp: the same level curve on every run
        dev.add_endpoint("ep")
        options = elk.EndpointOptions(port=0, name="ep", http_address="127.0.0.1",
                                       http_port=0, http_control=True)
        with ctx.serve(options).start() as endpoint:
            options.port, options.http_port = endpoint.port, endpoint.http_port
            yield Station(ctx, dev, process, guards, endpoint, options)
```

Free ports (`port=0`, read back with \ref elk::core::Endpoint::port "Endpoint.port", or \ref elk::core::Served "Served.port" with \ref elk::core::serve "serve()") matter as soon as tests run in parallel: any two tests may run at once.

## unittest

pytest is not required. Plain `unittest` tests need only the library.

In the example's tests, `ps` is the `pump_station` module, and `setUp` builds the station with `running_station()`. `self.station` and `self.plc` are the station and its client. `read_status()` and `raise_setpoint()` are the two small functions standing in for our code under test:

```python
class PumpStationTest(unittest.TestCase):
    def setUp(self):
        manager = ps.running_station()
        self.station = manager.__enter__()
        self.addCleanup(manager.__exit__, None, None, None)
        self.plc = self.station.client()
        self.addCleanup(self.plc.close)

    def run_until(self, condition, step=10.0, limit=2000):
        # ticks the process in `step` simulated seconds until condition() is true
        ...

    def test_setpoint_rules(self):
        self.assertTrue(raise_setpoint(self.plc, 1.0))
        self.assertEqual(read_status(self.plc)["setpoint"], 3.5)
        self.assertFalse(raise_setpoint(self.plc, 10.0))          # put back by the callback
        self.assertEqual(read_status(self.plc)["setpoint"], 3.5)  # the last good value
        self.assertEqual(self.station.guards.repaired, 1)

    def test_alarms_event_log_and_fifo(self):
        process = self.station.process
        self.plc.write("holding", ps.MODE, "u16", ps.MANUAL)
        self.run_until(lambda: process.high)
        self.assertTrue(read_status(self.plc)["high"])
        self.plc.write("coil", ps.RUN_COMMAND, "bool", True)
        self.run_until(lambda: process.low)
        self.assertEqual(self.plc.fifo(ps.ALARM_FIFO), [ps.EV_HIGH_ON, ps.EV_LOW_ON])
```

```bash
make python-examples      # builds libelk.so, runs pump_station.py and these tests
```

```text
.......
----------------------------------------------------------------------
Ran 8 tests in 0.183s

OK
```

The tests check the station and the client together: that the setpoint raiser copes with a repaired write, that a status screen shows the alarms, and that an injected exception 06 reaches the caller:

```python
def test_client_survives_an_injected_exception(self):
    self.station.http("PUT", "/api/devices/1/faults/error", {"code": 6})
    with self.assertRaises(ModbusException) as raised:
        read_status(self.plc)
    self.assertEqual(raised.exception.code, 6)
    self.station.http("DELETE", "/api/devices/1/faults/error")
    self.assertEqual(read_status(self.plc)["site"], "NORTH-01")
```

> **Note:** The library's log is process-wide and goes to stderr. The example silences it with
> `elk.set_log_level("off")` in `setUpModule()`; leave it on while debugging, or collect it with a
> [log sink](../library/library-lifetimes.md#logging).

## pytest

Here is the same fixture as a pytest fixture, in [`conftest.py`](https://github.com/BolvicBolvicovic/elk/blob/main/examples/python/conftest.py):

```python
@pytest.fixture
def station():
    import pump_station
    elk.set_log_level("off")
    with pump_station.running_station() as st:
        yield st
    elk.set_log_level("info")
```

And here are tests that use it, parametrized:

```python
@pytest.mark.parametrize("setpoint", [0.0, 0.4, 4.6, 9.0, float("nan")])
def test_bad_setpoints_are_repaired(station, setpoint):
    with station.client() as plc:
        plc.write_f32(ps.SETPOINT, setpoint)   # a write is never refused; the callback repairs it
    assert station.dev.get_value("setpoint") == 2.5
```

pytest is not a dependency of elk, so `make python-examples` runs only the unittest file. To run everything, the unittest tests too, we install pytest and run it:

```bash
pip install pytest
PYTHONPATH=python python3 -m pytest examples/python
```

A simpler fixture around \ref elk::core::serve "serve()" with a config is in `examples/python/conftest.py` (`meter`).

## Habits that keep tests reliable

- One context per test, closed by a `with` or a cleanup, so ports and threads never leak.
- Move simulated time with a function, not `time.sleep()`. We put the model behind `tick(dt)` and keep the thread of [threads and locks](../library/library-lifetimes.md#threads-in-python) for demos.
- Use `probe()` or a first request to wait for readiness. The transport listens as soon as `serve()` returns, so a client can connect before the first step.
- Assert on the audit trail and on the metrics (`Endpoint.metrics()`) to check what our client sent, not only what it received.
- Use faults from the control API (or from a config) to see how our client reacts to exceptions, delays, dropped replies and disconnects.

Frame hooks, which show and rewrite what an endpoint sends, are covered in [hooks](../library/library-hooks.md#watching-and-rewriting-frames).

## Where next

A fresh station per test needs the habits of this page and little else. The pages below cover the package, the rules for threads and shutdown, and the tutorial step that builds the first test, and the references at the end hold the rest.

- [Embedding elk in C and Python](../library/library-start.md) shows the package and how to install it.
- [Logs, control, threads and lifetimes](../library/library-lifetimes.md) has the rules for threads and shutdown.
- [Tutorial step 7: Test your client](../tutorial/tutorial-test.md) builds the first test.
- The \ref core.py "Python API" is the complete reference.
- [Config reference](../config/format.md): machines, faults and schedules for behaviour that code should not carry.
- [Profiles](https://github.com/BolvicBolvicovic/elk/tree/main/profiles): ready-made devices to serve with `elk.serve(config=...)`.
- [Runtime control API](../observability/api/control-api.md) and the [web UI](../observability/web-ui.md).
- [Importing from CSV and pymodbus](../import/import-overview.md): generate the device from your register list.
