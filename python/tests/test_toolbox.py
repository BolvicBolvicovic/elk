"""Toolbox parity: faults, behaviours and config forms from Python (mirrors tests/toolbox.c)."""
import socket
import time
import unittest

import mogbus
from mogbus import MogbusError

from test_mogbus import free_port, mbap_read


class FaultTest(unittest.TestCase):
    def setUp(self):
        self.ctx = mogbus.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1)
        self.dev.add_point("holding", 0, "u16", 0x1234)

    def serve(self):
        port = free_port()
        server = self.ctx.serve(port=port).start()
        self.addCleanup(server.close)
        sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        self.addCleanup(sock.close)
        return sock

    def test_exception_fault_reaches_the_wire_and_clears(self):
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])
        self.dev.set_fault("exception", code=6)
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 6))
        info = self.dev.info().faults["exception"]
        self.assertEqual((info.code, info.percent, info.scheduled), (6, 100, False))
        self.dev.set_fault(mogbus.FaultKind.EXCEPTION, code=4)  # replaces
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 4))
        self.dev.clear_fault("exception")
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])
        self.assertNotIn("exception", self.dev.info().faults)
        self.dev.clear_fault("exception")  # no-op

    def test_percent_zero_never_fires_and_delay_is_reported(self):
        self.dev.set_fault("drop", percent=0)
        self.dev.set_fault("delay", delay_ms=250, percent=40)
        faults = self.dev.info().faults
        self.assertEqual(faults["drop"].percent, 0)
        self.assertEqual((faults["delay"].delay_ms, faults["delay"].percent), (250, 40))
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])

    def test_schedule_fires_for_its_count(self):
        self.dev.set_fault("exception", code=6, schedule=[(0, 2)])
        self.assertTrue(self.dev.info().faults["exception"].scheduled)
        sock = self.serve()
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 6))
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 6))
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])
        self.dev.set_fault("exception", code=5, schedule=[{"after_ms": 0, "count": 1}])
        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 5))
        self.assertEqual(mbap_read(sock, 1, 0), [0x1234])

    def test_corrupt_register_changes_the_value(self):
        self.dev.set_fault("corrupt", mode="register")
        sock = self.serve()
        self.assertNotEqual(mbap_read(sock, 1, 0), [0x1234])
        self.dev.set_fault("corrupt", mode=mogbus.CorruptMode.PDU)
        self.assertIn("corrupt", self.dev.info().faults)

    def test_sensor_disconnect_and_restart_kinds_are_accepted(self):
        self.dev.set_fault("sensor-disconnect")
        self.dev.set_fault(mogbus.FaultKind.RESTART, percent=0)
        self.assertEqual(sorted(self.dev.info().faults), ["restart", "sensor-disconnect"])

    def test_invalid_faults_raise(self):
        cases = [
            (("delay",), {}, "delay_ms"),
            (("delay",), {"delay_ms": 60001}, "delay_ms"),
            (("drop",), {"delay_ms": 5}, "delay_ms"),
            (("drop",), {"code": 4}, "code"),
            (("exception",), {}, "code"),
            (("exception",), {"code": 9}, "reserved"),
            (("exception",), {"code": 12}, "code"),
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
                with self.assertRaisesRegex(MogbusError, why):
                    self.dev.set_fault(*args, **kwargs)
        with self.assertRaisesRegex(MogbusError, "fault kind"):
            self.dev.clear_fault("nope")

    def test_faults_are_checked_against_running_servers(self):
        server = self.ctx.serve(mogbus.ServerOptions(mode="udp", port=free_port(socket.SOCK_DGRAM)))
        with self.assertRaisesRegex(MogbusError, "disconnect"):
            self.dev.set_fault("disconnect")
        with self.assertRaisesRegex(MogbusError, "checksum|MBAP"):
            self.dev.set_fault("corrupt", mode="checksum")
        server.close()


class BehaviourTest(unittest.TestCase):
    def setUp(self):
        self.ctx = mogbus.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1)

    def test_sine(self):
        # Phase 90 degrees starts at the peak; a one-day period barely moves during the test.
        self.dev.add_point("input", 0, "s16", sine=mogbus.Sine(200, 30, 86400000, 90))
        self.dev.add_point("input", 1, "s16", sine={"offset": 5, "amplitude": 0, "period_ms": 1000})
        self.assertEqual(self.dev.get_value("input", 0), 230)
        self.assertEqual(self.dev.get_value("input", 1), 5)
        p = self.dev.points()[0]
        self.assertEqual(p.kind, "sine")
        self.assertEqual(p.sine, mogbus.Sine(200, 30, 86400000, 90))

    def test_lag_follows_a_point_and_a_constant(self):
        self.dev.add_point("holding", 1, "u16", 400)
        self.dev.add_point("input", 1, "u16",
                           lag=mogbus.Lag(("holding", 1), 86400000, initial=100))
        self.dev.add_point("input", 2, "u16", lag={"target": 5, "tau_ms": 1000, "gain": 2, "offset": 1})
        self.assertIn(self.dev.get_value("input", 1), (100, 101))
        self.assertEqual(self.dev.get_value("input", 2), 11)
        info = self.dev.points()[1]
        self.assertEqual(info.kind, "lag")
        self.assertEqual(info.lag.target, (mogbus.Space.HOLDING, 1))
        self.assertEqual((info.lag.tau_ms, info.lag.initial, info.lag.gain), (86400000, 100, 1))
        self.assertIsNone(self.dev.points()[2].lag.initial)

    def test_noise_stays_inside_its_amplitude(self):
        self.dev.add_point("holding", 0, "u16", 1000, noise=mogbus.Noise(5, every_ms=1))
        for _ in range(20):
            self.assertTrue(995 <= self.dev.get_value("holding", 0) <= 1005)
            time.sleep(0.002)
        p = self.dev.points()[0]
        self.assertEqual(p.kind, "model")
        self.assertEqual(p.noise, mogbus.Noise(5, 1, "uniform"))
        self.dev.add_point("holding", 1, "u16", 7, noise={"amplitude": 2, "distribution": "gaussian"})
        self.assertEqual(self.dev.points()[1].noise, mogbus.Noise(2, 1000, "gaussian"))
        self.assertIsNone(self.dev.points()[1].degradation)

    def test_noise_on_a_ramp_and_a_sine(self):
        self.dev.add_point("holding", 0, "u16", ramp={"from": 100, "to": 100, "step": 1, "every_ms": 1000},
                           noise={"amplitude": 1})
        self.dev.add_point("holding", 1, "u16", sine=mogbus.Sine(500, 0, 1000), noise={"amplitude": 1})
        self.assertEqual(self.dev.points()[0].kind, "ramp")
        self.assertEqual(self.dev.points()[1].kind, "sine")
        for i in (0, 1):
            self.assertTrue(abs(self.dev.get_value("holding", i) - (100, 500)[i]) <= 1)

    def test_degradation_fail_and_roundtrip(self):
        self.dev.add_point("holding", 0, "u16", 3,
                           degradation=mogbus.Degradation(fail_after_ms=0, drift_per_hour=2, after_ms=5))
        self.dev.add_point("coil", 0, "bool", 1, degradation={"stuck_after_ms": 10})
        d = self.dev.points()[0].degradation
        self.assertEqual((d.after_ms, d.drift_per_hour, d.fail_after_ms, d.stuck_after_ms), (5, 2, 0, None))
        self.assertEqual(self.dev.points()[1].degradation, mogbus.Degradation(stuck_after_ms=10))
        port = free_port()
        server = self.ctx.serve(port=port).start()
        self.addCleanup(server.close)
        with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
            self.assertEqual(mbap_read(sock, 1, 0), ("exception", 4))

    def test_invalid_behaviours_raise(self):
        d = self.dev
        with self.assertRaisesRegex(MogbusError, "only one of"):
            d.add_point("holding", 0, "u16", sine=mogbus.Sine(0, 1, 1000), lag=mogbus.Lag(1, 1000))
        with self.assertRaises(MogbusError):
            d.add_point("holding", 0, "u16", sine=mogbus.Sine(0, 1, 0))
        with self.assertRaises(MogbusError):
            d.add_point("holding", 0, "u16", sine=mogbus.Sine(0, float("inf"), 1000))
        with self.assertRaisesRegex(MogbusError, "invalid sine"):
            d.add_point("holding", 0, "u16", sine={"bogus": 1})
        with self.assertRaisesRegex(MogbusError, "must be a Sine"):
            d.add_point("holding", 0, "u16", sine=5)
        with self.assertRaises(MogbusError):
            d.add_point("coil", 0, "bool", sine=mogbus.Sine(0, 1, 1000))
        with self.assertRaisesRegex(MogbusError, "itself"):
            d.add_point("holding", 0, "u16", lag=mogbus.Lag(("holding", 0), 1000))
        with self.assertRaises(MogbusError):
            d.add_point("holding", 0, "u16", lag=mogbus.Lag(1, 0))
        with self.assertRaisesRegex(MogbusError, "target"):
            d.add_point("holding", 0, "u16", lag=mogbus.Lag(("holding", 1, 2), 1000))
        with self.assertRaises(MogbusError):
            d.add_point("holding", 0, "u16", noise=mogbus.Noise(-1))
        with self.assertRaisesRegex(MogbusError, "noise distribution"):
            d.add_point("holding", 0, "u16", noise=mogbus.Noise(1, distribution="pink"))
        with self.assertRaises(MogbusError):
            d.add_point("coil", 0, "bool", noise=mogbus.Noise(1))
        with self.assertRaises(MogbusError):
            d.add_point("holding", 0, "u16", degradation=mogbus.Degradation(noise_growth_per_hour=-1))
        with self.assertRaises(MogbusError):
            d.add_point("coil", 0, "bool", degradation=mogbus.Degradation(drift_per_hour=1))
        with self.assertRaises(MogbusError):
            d.add_point("holding", 0, "u16", clock="hour", noise=mogbus.Noise(1))
        self.assertEqual(d.points(), [])


class AddFormsTest(unittest.TestCase):
    def setUp(self):
        self.ctx = mogbus.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1)
        self.dev.add_point("holding", 0, "u16", 5)
        try:
            self.dev.add_forms("")
        except MogbusError as exc:
            self.assertEqual(exc.status, mogbus.Status.UNSUPPORTED)
            self.skipTest("the library was built without config support")

    def test_points_actions_and_faults(self):
        self.dev.add_forms("""
            (holding 1 (static 7))
            (coil 0 (static #f)
              (on-write (when self (set! (holding 0) 0) (set! self #f))))
            (fault (kind exception) (code 6) (percent 0))
        """)
        info = self.dev.info()
        self.assertEqual(info.point_counts["holding"], 2)
        self.assertEqual(info.faults["exception"].code, 6)
        actions = self.dev.actions()
        self.assertEqual((actions[0].event, actions[0].address), ("write", 0))
        port = free_port()
        server = self.ctx.serve(port=port).start()
        self.addCleanup(server.close)
        with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
            # FC 5: write coil 0 on; the action clears holding 0.
            import struct
            sock.sendall(struct.pack(">HHHBBHH", 1, 0, 6, 1, 5, 0, 0xFF00))
            sock.recv(256)
        self.assertEqual(self.dev.get_value("holding", 0), 0)
        with self.assertRaisesRegex(MogbusError, "only one"):
            self.dev.add_forms("(fault (kind exception) (code 4))")

    def test_machine(self):
        self.dev.add_forms("""
            (machine blink
              (initial on)
              (state on (on-enter (set! (holding 0) 1)))
              (state off (on-enter (set! (holding 0) 2)))
              (transition on off (after-ms 40))
              (transition off on (after-ms 40)))
        """)
        self.assertEqual(self.dev.get_value("holding", 0), 1)
        deadline = time.time() + 2
        seen = set()
        while time.time() < deadline and seen != {1, 2}:
            seen.add(self.dev.get_value("holding", 0))
            time.sleep(0.01)
        self.assertEqual(seen, {1, 2})

    def test_define_action_at_top_level(self):
        self.dev.add_forms("""
            (define-action bump (param step 1) (set! self (+ self step)))
            (holding 1 (static 0) (on-read (bump (step 5))))
        """)
        action = self.dev.actions()[0]
        self.assertEqual((action.name, action.event, action.params), ("bump", "read", {"step": 5.0}))

    def test_rejected_forms(self):
        for text, why in (("(unit-id 9)", "unit-id"), ("(any-unit on)", "any-unit"),
                          ('(servers "a")', "servers"), ("(holding 0 (static 1))", "already"),
                          ("(holding 1 (static 1)", "syntax|paren|end"), ("(bogus 1)", "unknown item")):
            with self.subTest(text=text):
                with self.assertRaisesRegex(MogbusError, why) as caught:
                    self.dev.add_forms(text)
                self.assertEqual(caught.exception.status, mogbus.Status.CONFIG)
        self.assertEqual(self.dev.info().unit_id, 1)
        self.dev.add_forms("")


if __name__ == "__main__":
    unittest.main()
