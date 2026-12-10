"""Toolbox parity: faults, behaviours and config forms from Python (mirrors tests/toolbox.c)."""
import contextlib
import io
import socket
import struct
import time
import unittest

import elk
from elk import ElkError

from test_elk import mbap_read


class FaultTest(unittest.TestCase):
    def setUp(self):
        self.ctx = elk.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1)
        self.dev.add_point("holding", 0, "u16", 0x1234)
        self.dev.add_endpoint("ep")

    def serve(self):
        endpoint = self.ctx.serve(port=0, id="ep").start()
        port = endpoint.port
        self.addCleanup(endpoint.close)
        sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        self.addCleanup(sock.close)
        return sock

    def test_exception_fault_reaches_the_wire_and_clears(self):
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])
        self.dev.set_fault("error", code=6)
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 6))
        info = self.dev.info().faults["error"]
        self.assertEqual((info.code, info.percent, info.scheduled), (6, 100, False))
        self.dev.set_fault(elk.FaultKind.ERROR, code=4)  # replaces
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 4))
        self.dev.clear_fault("error")
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])
        self.assertNotIn("error", self.dev.info().faults)
        with self.assertRaises(elk.ElkError):
            self.dev.clear_fault("error")  # not set

    def test_error_fault_without_code_answers_exception_04(self):
        sock = self.serve()
        self.dev.set_fault("error")
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 4))
        self.assertEqual(self.dev.info().faults["error"].code, 0)
        self.dev.set_fault("error", code=2)
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 2))

    def test_percent_zero_never_fires_and_delay_is_reported(self):
        self.dev.set_fault("drop", percent=0)
        self.dev.set_fault("delay", delay_ms=250, percent=40)
        faults = self.dev.info().faults
        self.assertEqual(faults["drop"].percent, 0)
        self.assertEqual((faults["delay"].delay_ms, faults["delay"].percent), (250, 40))
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])

    def test_schedule_fires_for_its_count(self):
        self.dev.set_fault("error", code=6, schedule=[(0, 2)])
        self.assertTrue(self.dev.info().faults["error"].scheduled)
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 6))
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 6))
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])
        self.dev.set_fault("error", code=5, schedule=[{"after_ms": 0, "count": 1}])
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 5))
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])

    def test_corrupt_register_changes_the_value(self):
        self.dev.set_fault("corrupt", mode="register")
        sock = self.serve()
        self.assertNotEqual(mbap_read(sock, 1, 0), [0x1234])
        self.dev.set_fault("corrupt", mode=elk.CorruptMode.PDU)
        self.assertIn("corrupt", self.dev.info().faults)

    def test_sensor_disconnect_and_restart_kinds_are_accepted(self):
        self.dev.set_fault("sensor-disconnect")
        self.dev.set_fault(elk.FaultKind.RESTART, percent=0)
        self.assertEqual(sorted(self.dev.info().faults), ["restart", "sensor-disconnect"])

    def test_invalid_faults_raise(self):
        cases = [
            (("delay",), {}, "delay_ms"),
            (("delay",), {"delay_ms": 60001}, "delay_ms"),
            (("drop",), {"delay_ms": 5}, "delay_ms"),
            (("drop",), {"code": 4}, "code"),
            (("error",), {"code": 9}, "reserved"),
            (("error",), {"code": 12}, "code"),
            (("drop",), {"percent": 101}, "percent"),
            (("drop",), {"percent": 50, "schedule": [(0, 1)]}, "percent"),
            (("drop",), {"schedule": [(0, 0)]}, "schedule"),
            (("drop",), {"schedule": [(0, 1)] * 9}, "schedule"),
            (("drop",), {"schedule": [(86400001, 1)]}, "schedule"),
            (("drop",), {"schedule": [(1, 2, 3)]}, "schedule"),
            (("corrupt",), {"mode": "nope"}, "corrupt mode"),
            (("nope",), {}, "fault kind"),
        ]
        for args, kwargs, why in cases:
            with self.subTest(args=args, kwargs=kwargs):
                with self.assertRaisesRegex(ElkError, why):
                    self.dev.set_fault(*args, **kwargs)
        with self.assertRaisesRegex(ElkError, "fault kind"):
            self.dev.clear_fault("nope")

    def test_faults_are_checked_against_running_endpoints(self):
        endpoint = self.ctx.serve(elk.EndpointOptions(transport="udp", port=0, id="ep"))
        with self.assertRaisesRegex(ElkError, "disconnect"):
            self.dev.set_fault("disconnect")
        with self.assertRaisesRegex(ElkError, "checksum|MBAP"):
            self.dev.set_fault("corrupt", mode="checksum")
        endpoint.close()


class EndpointFaultTest(unittest.TestCase):
    """Endpoint faults (mirrors tests/link_fault.c): the endpoint's, not a device's."""

    def setUp(self):
        self.ctx = elk.Context()
        self.addCleanup(self.ctx.close)
        dev = self.ctx.add_device(1)
        dev.add_point("holding", 0, "u16", 0x1234)
        dev.add_endpoint("ep")
        self.endpoint = self.ctx.serve(port=0, id="ep").start()
        port = self.port = self.endpoint.port
        self.addCleanup(self.endpoint.close)
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        self.addCleanup(self.sock.close)

    def test_drop_leaves_the_connection_open_and_clears(self):
        self.endpoint.set_fault("drop")
        self.sock.sendall(struct.pack(">HHHBBHH", 1, 0, 6, 1, 3, 0, 1))
        self.sock.settimeout(0.3)
        with self.assertRaises(socket.timeout):
            self.sock.recv(256)
        self.sock.settimeout(2)
        self.endpoint.clear_fault(elk.FaultKind.DROP)
        self.assertEqual(mbap_read(self.sock, 1, 0), [0x1234])
        self.assertIn('elk_endpoint_faults_total{kind="drop"} 1', self.endpoint.metrics())

    def test_restart_closes_everything_then_serves_again(self):
        self.ctx.find_device(1).set_value("holding", 0, 0x4321)
        self.endpoint.set_fault("restart", delay_ms=2000)
        self.sock.sendall(struct.pack(">HHHBBHH", 1, 0, 6, 1, 3, 0, 1))
        try:
            data = self.sock.recv(256)
        except ConnectionResetError:
            data = b""
        self.assertEqual(data, b"")  # the reply was not written, the connection ended
        self.assertIn('elk_endpoint_faults_total{kind="restart"} 1', self.endpoint.metrics())
        # Windows retries a refused connect for about a second: a timeout means refused there too.
        with self.assertRaises((ConnectionRefusedError, socket.timeout)):
            socket.create_connection(("127.0.0.1", self.port), timeout=0.5)
        self.endpoint.clear_fault("restart")
        deadline = time.monotonic() + 5
        while True:
            try:
                sock = socket.create_connection(("127.0.0.1", self.port), timeout=1)
                break
            except (ConnectionRefusedError, socket.timeout):  # a refusal times out on Windows
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.02)
        self.addCleanup(sock.close)
        sock.settimeout(2)
        self.assertEqual(mbap_read(sock, 1, 0), [0x4321])  # the device kept its state

    def test_down_time_belongs_to_the_restart_of_an_endpoint(self):
        with self.assertRaisesRegex(ElkError, "delay_ms"):
            self.endpoint.set_fault("drop", delay_ms=5)
        with self.assertRaisesRegex(ElkError, "delay_ms"):
            self.endpoint.set_fault("restart", delay_ms=60001)
        self.endpoint.set_fault("restart", delay_ms=60000, percent=10)
        self.endpoint.clear_fault("restart")

    def test_set_replaces_and_clear_requires_a_fault(self):
        self.assertIsNone(self.endpoint.fault("delay"))
        self.endpoint.set_fault("delay", delay_ms=5)
        self.assertEqual(self.endpoint.fault(elk.FaultKind.DELAY), {"percent": 100, "delay_ms": 5})
        self.endpoint.set_fault("delay", delay_ms=6, schedule=[(0, 1)])
        self.assertEqual(self.endpoint.fault("delay"), {"schedule": [(0, 1)], "delay_ms": 6})
        self.endpoint.clear_fault("delay")
        self.assertIsNone(self.endpoint.fault("delay"))
        with self.assertRaises(ElkError):
            self.endpoint.clear_fault("delay")

    def test_invalid_server_faults_raise(self):
        cases = [
            (("error",), {}),
            (("restart",), {"delay_ms": 60001}),
            (("drop",), {"delay_ms": 5}),
            (("sensor-disconnect",), {}),
            (("delay",), {}),
            (("drop",), {"percent": 101}),
            (("corrupt",), {"mode": "checksum"}),
            (("corrupt",), {"mode": "register"}),
            (("drop",), {"percent": 50, "schedule": [(0, 1)]}),
        ]
        for args, kwargs in cases:
            with self.subTest(args=args, kwargs=kwargs):
                with self.assertRaises(ElkError):
                    self.endpoint.set_fault(*args, **kwargs)
        with self.assertRaises(ElkError):
            self.endpoint.clear_fault("error")

    def test_disconnect_is_for_tcp_modes_only(self):
        self.endpoint.set_fault("disconnect")
        self.ctx.find_device(1).add_endpoint("udp")
        udp = self.ctx.serve(elk.EndpointOptions(transport="udp", port=0, id="udp"))
        self.addCleanup(udp.close)
        with self.assertRaisesRegex(ElkError, "disconnect"):
            udp.set_fault("disconnect")
        udp.set_fault("drop")


class BehaviourTest(unittest.TestCase):
    def setUp(self):
        self.ctx = elk.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1)

    def test_sine(self):
        # Phase 90 degrees starts at the peak; a one-day period barely moves during the test.
        self.dev.add_point("input", 0, "s16", sine=elk.Sine(200, 30, 86400000, 90))
        self.dev.add_point("input", 1, "s16", sine={"offset": 5, "amplitude": 0, "period_ms": 1000})
        self.assertEqual(self.dev.get_value("input", 0), 230)
        self.assertEqual(self.dev.get_value("input", 1), 5)
        p = self.dev.points()[0]
        self.assertEqual(p.kind, "sine")
        self.assertEqual(p.sine, elk.Sine(200, 30, 86400000, 90))

    def test_lag_follows_a_point_and_a_constant(self):
        self.dev.add_point("holding", 1, "u16", 400)
        self.dev.add_point("input", 1, "u16",
                           lag=elk.Lag(("holding", 1), 86400000, initial=100))
        self.dev.add_point("input", 2, "u16", lag={"target": 5, "tau_ms": 1000, "gain": 2, "offset": 1})
        self.assertIn(self.dev.get_value("input", 1), (100, 101))
        self.assertEqual(self.dev.get_value("input", 2), 11)
        info = self.dev.points()[1]
        self.assertEqual(info.kind, "lag")
        self.assertEqual(info.lag.target, (elk.Space.HOLDING, 1))
        self.assertEqual((info.lag.tau_ms, info.lag.initial, info.lag.gain), (86400000, 100, 1))
        self.assertIsNone(self.dev.points()[2].lag.initial)

    def test_noise_stays_inside_its_amplitude(self):
        self.dev.add_point("holding", 0, "u16", 1000, noise=elk.Noise(5, every_ms=1))
        for _ in range(20):
            self.assertTrue(995 <= self.dev.get_value("holding", 0) <= 1005)
            time.sleep(0.002)
        p = self.dev.points()[0]
        self.assertEqual(p.kind, "model")
        self.assertEqual(p.noise, elk.Noise(5, 1, "uniform"))
        self.dev.add_point("holding", 1, "u16", 7, noise={"amplitude": 2, "distribution": "gaussian"})
        self.assertEqual(self.dev.points()[1].noise, elk.Noise(2, 1000, "gaussian"))
        self.assertIsNone(self.dev.points()[1].degradation)

    def test_noise_on_a_ramp_and_a_sine(self):
        self.dev.add_point("holding", 0, "u16", ramp={"from": 100, "to": 100, "step": 1, "every_ms": 1000},
                           noise={"amplitude": 1})
        self.dev.add_point("holding", 1, "u16", sine=elk.Sine(500, 0, 1000), noise={"amplitude": 1})
        self.assertEqual(self.dev.points()[0].kind, "ramp")
        self.assertEqual(self.dev.points()[1].kind, "sine")
        for i in (0, 1):
            self.assertTrue(abs(self.dev.get_value("holding", i) - (100, 500)[i]) <= 1)

    def test_degradation_fail_and_roundtrip(self):
        self.dev.add_point("holding", 0, "u16", 3,
                           degradation=elk.Degradation(fail_after_ms=0, drift_per_hour=2, after_ms=5))
        self.dev.add_point("coil", 0, "bool", 1, degradation={"stuck_after_ms": 10})
        d = self.dev.points()[0].degradation
        self.assertEqual((d.after_ms, d.drift_per_hour, d.fail_after_ms, d.stuck_after_ms), (5, 2, 0, None))
        self.assertEqual(self.dev.points()[1].degradation, elk.Degradation(stuck_after_ms=10))
        self.dev.add_endpoint("ep")
        endpoint = self.ctx.serve(port=0, id="ep").start()
        port = endpoint.port
        self.addCleanup(endpoint.close)
        with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
            self.assertEqual(mbap_read(sock, 1, 0), ("exception", 4))

    def test_invalid_behaviours_raise(self):
        d = self.dev
        with self.assertRaisesRegex(ElkError, "only one of"):
            d.add_point("holding", 0, "u16", sine=elk.Sine(0, 1, 1000), lag=elk.Lag(1, 1000))
        with self.assertRaises(ElkError):
            d.add_point("holding", 0, "u16", sine=elk.Sine(0, 1, 0))
        with self.assertRaises(ElkError):
            d.add_point("holding", 0, "u16", sine=elk.Sine(0, float("inf"), 1000))
        with self.assertRaisesRegex(ElkError, "invalid sine"):
            d.add_point("holding", 0, "u16", sine={"bogus": 1})
        with self.assertRaisesRegex(ElkError, "must be a Sine"):
            d.add_point("holding", 0, "u16", sine=5)
        with self.assertRaises(ElkError):
            d.add_point("coil", 0, "bool", sine=elk.Sine(0, 1, 1000))
        with self.assertRaisesRegex(ElkError, "itself"):
            d.add_point("holding", 0, "u16", lag=elk.Lag(("holding", 0), 1000))
        with self.assertRaises(ElkError):
            d.add_point("holding", 0, "u16", lag=elk.Lag(1, 0))
        with self.assertRaisesRegex(ElkError, "target"):
            d.add_point("holding", 0, "u16", lag=elk.Lag(("holding", 1, 2), 1000))
        with self.assertRaises(ElkError):
            d.add_point("holding", 0, "u16", noise=elk.Noise(-1))
        with self.assertRaisesRegex(ElkError, "noise distribution"):
            d.add_point("holding", 0, "u16", noise=elk.Noise(1, distribution="pink"))
        with self.assertRaises(ElkError):
            d.add_point("coil", 0, "bool", noise=elk.Noise(1))
        with self.assertRaises(ElkError):
            d.add_point("holding", 0, "u16", degradation=elk.Degradation(noise_growth_per_hour=-1))
        with self.assertRaises(ElkError):
            d.add_point("coil", 0, "bool", degradation=elk.Degradation(drift_per_hour=1))
        with self.assertRaises(ElkError):
            d.add_point("holding", 0, "u16", clock="hour", noise=elk.Noise(1))
        self.assertEqual(d.points(), [])


if __name__ == "__main__":
    unittest.main()


class CustomFaultTest(unittest.TestCase):
    def setUp(self):
        self.ctx = elk.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1)
        for i in range(4):
            self.dev.add_point("holding", i, "u16", 10 * (i + 1))
        self.dev.add_endpoint("ep")

    def serve(self):
        endpoint = self.ctx.serve(port=0, id="ep").start()
        port = endpoint.port
        self.addCleanup(endpoint.close)
        sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        self.addCleanup(sock.close)
        return sock

    def test_handler_sees_target_access_and_fired(self):
        seen = []
        self.dev.set_custom_fault("watch", lambda dev, target, access, fired: seen.append((dev, target, access, fired)),
                                  target=elk.FaultTarget.point("holding", 2), every=2)
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 2, 1), [30])
        self.assertEqual(mbap_read(sock, 1, 1, 2), [20, 30])
        self.assertEqual(mbap_read(sock, 1, 0, 1), [10])  # does not touch the point: no call
        self.assertEqual(len(seen), 2)
        dev, target, access, fired = seen[0]
        self.assertIs(dev, self.dev)
        self.assertEqual(target, elk.FaultTarget.point(elk.Space.HOLDING, 2))
        self.assertEqual((access.kind, access.space, access.address, access.count, access.function_code),
                         (elk.AccessKind.READ, elk.Space.HOLDING, 2, 1, 3))
        self.assertIsNone(access.values)
        self.assertEqual([s[3] for s in seen], [True, False])
        self.assertEqual(seen[1][2].address, 1)

    def test_handler_decouples_two_points_while_firing(self):
        def decouple(dev, target, access, fired):
            if fired:
                dev.write("holding", 1, [777])
            else:
                dev.write("holding", 1, dev.read("holding", 0, 1))

        self.dev.set_custom_fault("decouple", decouple, target=elk.FaultTarget.point("holding", 1), every=2)
        self.dev.write("holding", 0, [55])
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 1), [777])
        self.assertEqual(mbap_read(sock, 1, 1), [55])

    def test_set_replace_list_and_clear(self):
        calls = []
        first = lambda dev, target, access, fired: calls.append("first")
        second = lambda dev, target, access, fired: calls.append("second")
        self.dev.set_custom_fault("a", first, function_codes=[3], address=(0, 3))
        self.dev.set_custom_fault("b", first, every=3, fire=2, target=elk.FaultTarget.device())
        self.dev.set_custom_fault("a", second, function_codes=[3], address=(0, 3))  # replaces
        faults = self.dev.custom_faults()
        self.assertEqual([f.name for f in faults], ["a", "b"])
        self.assertIs(faults[0].handler, second)
        self.assertEqual((faults[0].function_codes, faults[0].address, faults[0].percent), ([3], (0, 3), 100))
        self.assertEqual((faults[1].every, faults[1].fire, faults[1].target), (3, 2, elk.FaultTarget()))
        sock = self.serve()
        mbap_read(sock, 1, 0)
        self.assertEqual(calls.count("second"), 1)
        self.dev.clear_custom_fault("a")
        self.dev.clear_custom_fault("b")
        self.assertEqual(self.dev.custom_faults(), [])
        with self.assertRaisesRegex(ElkError, "no custom fault"):
            self.dev.clear_custom_fault("a")
        calls.clear()
        mbap_read(sock, 1, 0)
        self.assertEqual(calls, [])

    def test_full_table_and_invalid_arguments_raise(self):
        noop = lambda dev, target, access, fired: None
        for name in "abcd":
            self.dev.set_custom_fault(name, noop)
        with self.assertRaisesRegex(ElkError, "at most 4"):
            self.dev.set_custom_fault("e", noop)
        self.dev.set_custom_fault("d", noop)  # replacing still works
        with self.assertRaises(ElkError):
            self.dev.set_custom_fault("", noop)
        with self.assertRaises(ElkError):
            self.dev.set_custom_fault("x", None)
        with self.assertRaises(ElkError):
            self.dev.set_custom_fault("x", noop, every=3, percent=50)
        with self.assertRaises(ElkError):
            self.dev.set_custom_fault("x", noop, target="holding")
        self.dev.clear_custom_fault("d")
        with self.assertRaisesRegex(ElkError, "point"):
            self.dev.set_custom_fault("x", noop, target=elk.FaultTarget.point("holding", 9))
        with self.assertRaisesRegex(ElkError, "table"):
            elk.FaultTarget.point("nope", 1)

    def test_a_handler_cannot_change_custom_faults(self):
        errors = []

        def handler(dev, target, access, fired):
            for call in (lambda: dev.set_custom_fault("inner", handler), lambda: dev.clear_custom_fault("outer")):
                try:
                    call()
                except ElkError as e:
                    errors.append(e.status)

        self.dev.set_custom_fault("outer", handler)
        mbap_read(self.serve(), 1, 0)
        self.assertEqual(errors, [elk.Status.INVALID, elk.Status.INVALID])
        self.assertEqual([f.name for f in self.dev.custom_faults()], ["outer"])

    def test_a_failing_or_raising_handler_still_serves_the_request(self):
        def boom(dev, target, access, fired):
            raise RuntimeError("expected by the test")

        self.dev.set_custom_fault("boom", boom)
        sock = self.serve()
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(mbap_read(sock, 1, 0), [10])
        self.assertIn("expected by the test", err.getvalue())
        self.dev.set_custom_fault("boom", lambda dev, target, access, fired: elk.Status.INVALID)
        self.assertEqual(mbap_read(sock, 1, 0), [10])
