"""Context.add_remote(), remote_write() and remote_read(): elk as the master of a PLC behind its slave side."""
import os
import socket
import tempfile
import time
import unittest

import elk
from support import free_port
from elk import Client, ElkError, Status


def wait_for(check, seconds=3.0):
    end = time.time() + seconds
    while time.time() < end:
        if check():
            return True
        time.sleep(0.01)
    return check()


CONFIG = """
(remote "plc" (port {port}) (timeout-ms {timeout}))
(endpoint "ep" (port 15020))
(device "dev-1" (id (modbus 1))
  (point "cmd" (id (modbus (coil 0))) (static #f)
    (on-write (when self
      (remote-write "plc" (holding 5) 7)
      (remote-read "plc" (input 3) (into (holding 7))))))
  (point "reply" (id (modbus (holding 7))) (static 0) (access read-only))
  (point "alive" (id (modbus (coil 2))) (static #f) (on-read (set! self (remote-ok? "plc"))) (access read-only)))
"""


class MqttRemoteTest(unittest.TestCase):
    """(remote (mqtt)) is an outbound publisher, not a Modbus client."""

    def test_add_mqtt_remote(self):
        with elk.Context() as ctx:
            ctx.add_remote("broker", framing="mqtt", address="127.0.0.1", port=1883)
            self.assertEqual([r.name for r in ctx.remotes], ["broker"])
            with self.assertRaisesRegex(ElkError, "IP address"):
                ctx.add_remote("named", framing="mqtt", address="broker.example")
            with self.assertRaisesRegex(ElkError, "serial"):
                ctx.add_remote("serial", framing="mqtt", path="/dev/ttyUSB0")

    def test_health_lists_endpoints_then_remotes(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1, "dev")
            dev.add_point("holding", 0, "u16")
            dev.add_endpoint("front")
            ctx.serve(port=0, name="front")
            ctx.add_remote("plc", port=free_port(), timeout_ms=200)
            health = ctx.health()
            self.assertEqual([(h.kind, h.name) for h in health], [("endpoint", "front"), ("remote", "plc")])
            self.assertEqual([h.state for h in health], [elk.State.UP, elk.State.STARTING])
            self.assertEqual(health[0].detail, "")

    def test_state_hook_reports_changes(self):
        seen = []
        with elk.Context() as ctx:
            ctx.set_state_hook(seen.append)
            dev = ctx.add_device(1, "dev")
            dev.add_point("holding", 0, "u16")
            dev.add_endpoint("front")
            endpoint = ctx.serve(port=0, name="front")
            self.assertEqual([(c.kind, c.name, c.previous, c.state, c.changes, c.detail) for c in seen],
                             [("endpoint", "front", elk.State.STARTING, elk.State.UP, 1, "")])
            endpoint.stop()
            ctx.health()
            self.assertEqual((seen[-1].state, seen[-1].detail), (elk.State.STOPPED, "stopped"))
            ctx.set_state_hook(None)
            count = len(seen)
            ctx.health()
            self.assertEqual(len(seen), count)

    def test_endpoint_restart_keeps_the_port_and_the_history(self):
        seen = []
        with elk.Context() as ctx:
            dev = ctx.add_device(1, "dev")
            dev.add_point("holding", 0, "u16")
            dev.add_endpoint("front")
            endpoint = ctx.serve(port=0, name="front").start()
            port = endpoint.port
            ctx.set_state_hook(seen.append)
            endpoint.restart()
            self.assertEqual(endpoint.port, port)
            self.assertEqual([c.state for c in seen], [elk.State.STOPPED, elk.State.UP])
            self.assertEqual(ctx.health()[0].changes, 3)
            endpoint.restart(reset=True)
            self.assertEqual(ctx.health()[0].changes, 1)
            endpoint.close()
            with self.assertRaisesRegex(ElkError, "closed"):
                endpoint.restart()

    def test_remove_remote(self):
        with elk.Context() as ctx:
            ctx.add_remote("one", port=1)
            ctx.add_remote("two", port=1)
            ctx.remove_remote("one")
            self.assertEqual([r.name for r in ctx.remotes], ["two"])
            with self.assertRaisesRegex(ElkError, "no remote called"):
                ctx.remove_remote("one")
            ctx.add_remote("one", port=1)
            self.assertEqual([r.name for r in ctx.remotes], ["two", "one"])
            gateway = ctx.add_device(1)
            gateway.set_gateway("two")
            with self.assertRaisesRegex(ElkError, "used by device"):
                ctx.remove_remote("two")
            ctx.remove_device(gateway)
            ctx.remove_remote("two")

    def test_mqtt_remote_is_no_modbus_target(self):
        with elk.Context() as ctx:
            ctx.add_remote("broker", framing="mqtt", address="127.0.0.1", port=1883)
            gw = ctx.add_device(1, "gw")
            with self.assertRaisesRegex(ElkError, "mqtt publisher"):
                gw.set_gateway("broker")
            with self.assertRaisesRegex(ElkError, "mqtt publisher"):
                ctx.remote_write("broker", "holding", 0, 1)

    def test_mqtt_topics_that_publish_at_one_place(self):
        with elk.Context() as ctx:
            a = ctx.add_device(1, "a")
            a.add_point("p", modbus=("holding", 0), mqtt="/t")
            with self.assertRaisesRegex(ElkError, "publishes this mqtt topic"):
                a.add_point("q", modbus=("holding", 1), mqtt="t")
            a.set_mqtt_prefix("/x")
            b = ctx.add_device(2, "b")
            b.add_point("p", modbus=("holding", 0), mqtt="t")
            with self.assertRaisesRegex(ElkError, "same mqtt topic 'x/t'"):
                b.set_mqtt_prefix("x/")

    def test_mqtt_remote_takes_commands_at_set_topics(self):
        port = free_port()
        root = "127.0.0.1:%d/pump/" % port
        with elk.Context() as broker, elk.Context() as ctx:
            broker.add_device(elk.ProtocolIds.device(1, "/other"), "other").add_endpoint("broker")
            broker.serve(name="broker", framing="mqtt", port=port).start()
            ctx.add_remote("up", framing="mqtt", port=port, subscribe=True)
            pump = ctx.add_device(elk.ProtocolIds.device(1, "/pump"), "pump")
            pump.add_point("setpoint", type="u16", value=1, mqtt="/setpoint")
            pump.add_point("locked", type="u16", value=2, mqtt="/locked", access="read-only")
            pump.add_endpoint("front")
            ctx.serve(name="front", port=0).start()     # its thread steps the context, the remote too
            with Client(framing="mqtt", port=port, timeout_ms=500) as client:
                def step_until(done):
                    for _ in range(200):
                        time.sleep(0.02)
                        if done():
                            return True
                    return False

                def command(topic, value):
                    client.write(mqtt=topic, type="u16", value=value)

                self.assertTrue(step_until(lambda: any(h.name == "up" and h.state == elk.State.UP
                                                       for h in ctx.health())))
                time.sleep(0.3)         # the SUBSCRIBE goes out right after the CONNACK
                command(root + "locked/set", 9)
                command(root + "setpoint", 8)       # not a command topic
                command(root + "setpoint/set", 7)
                self.assertTrue(step_until(lambda: pump.get_value("setpoint") == 7))
                self.assertEqual(pump.get_value("locked"), 2)

    def test_mqtt_remote_skips_a_message_too_long_to_hold(self):
        def publish(topic, payload):
            body = len(topic).to_bytes(2, "big") + topic.encode() + payload
            n, length = len(body), bytearray()
            while True:
                n, byte = n >> 7, n & 0x7F
                length.append(byte | (0x80 if n else 0))
                if not n:
                    return b"\x30" + bytes(length) + body

        with socket.socket() as broker:     # a broker of our own: elk's takes no packet this long
            broker.bind(("127.0.0.1", 0))
            broker.listen()
            broker.settimeout(10)
            port = broker.getsockname()[1]
            with elk.Context() as ctx:
                pump = ctx.add_device(elk.ProtocolIds.device(1, "/pump"), "pump")
                pump.add_point("setpoint", type="u16", value=1, mqtt="/setpoint")
                pump.add_endpoint("front")
                ctx.add_remote("up", framing="mqtt", port=port, subscribe=True)
                ctx.serve(name="front", port=0).start()
                conn, _ = broker.accept()
                with conn:
                    conn.settimeout(10)
                    conn.recv(1024)                             # CONNECT
                    conn.sendall(b"\x20\x02\x00\x00")            # CONNACK
                    conn.recv(1024)                             # SUBSCRIBE and the first publish
                    topic = f"127.0.0.1:{port}/pump/setpoint/set"
                    conn.sendall(publish(topic, b"9" * 3000) + publish(topic, b"7"))
                    for _ in range(200):
                        if pump.get_value("setpoint") == 7:
                            break
                        time.sleep(0.02)
                    self.assertEqual(pump.get_value("setpoint"), 7)

    def test_mqtt_publishes_and_writes_at_qos_1_and_2(self):
        for qos in (1, 2):
            port = free_port()
            root = "127.0.0.1:%d/pump/" % port
            with self.subTest(qos=qos), elk.Context() as broker, elk.Context() as ctx:
                broker.add_device(elk.ProtocolIds.device(1, "/other"), "other").add_endpoint("broker")
                broker.serve(name="broker", framing="mqtt", port=port).start()
                ctx.add_remote("up", framing="mqtt", port=port, qos=qos)
                pump = ctx.add_device(elk.ProtocolIds.device(1, "/pump"), "pump")
                pump.add_endpoint("front")
                for i in range(20):     # more than the window of 16
                    pump.add_point("p%d" % i, type="u16", value=i + 1, mqtt="/p%d" % i)
                with Client(framing="mqtt", port=port, timeout_ms=2000, qos=qos) as client:
                    box = elk.Mailbox()
                    client.subscribe(root + "#", box)
                    ctx.serve(name="front", port=0).start()
                    seen = set()
                    end = time.time() + 5
                    while len(seen) < 20 and time.time() < end:
                        try:
                            seen.add(box.receive(timeout_ms=100).topic)
                        except ElkError:
                            pass
                    self.assertEqual(len(seen), 20)
                    for i in range(3):
                        client.write(mqtt="free/topic", type="u16", value=i)

    def test_remote_read_and_write_reach_topics_of_an_mqtt_broker(self):
        port = free_port()
        config = """
        (remote "up" (mqtt) (port %d))
        (device "pump" (id (modbus 1) (mqtt "/pump"))
          (point "go" (id (modbus (coil 0))) (static #f)
            (on-write (remote-write "up" (mqtt "plant/go") self)
                      (remote-write "up" (mqtt "plant/speed") 42)))
          (point "fetch" (id (modbus (coil 1))) (static #f)
            (on-write (remote-read "up" (mqtt "plant/level") (into (holding 0)))))
          (point "level" (id (modbus (holding 0))) (static 0)))
        """ % port
        with elk.Context() as broker:
            broker.add_device(elk.ProtocolIds.device(1, "/other"), "other").add_endpoint("broker")
            broker.serve(name="broker", framing="mqtt", port=port).start()
            desc = elk.load_config_text(config + '(endpoint "front" (port 1502))')
            desc.endpoints[0].options.port = 0
            ctx = elk.Context.build(desc)
            self.addCleanup(ctx.close)
            server = ctx.endpoints[0].start()
            self.addCleanup(server.close)
            pump = ctx.find_device(1)
            with Client(framing="mqtt", port=port, timeout_ms=1000) as client:
                box = elk.Mailbox()
                client.subscribe("plant/speed", box, type="u16")
                client.subscribe("plant/go", box, type="bool")
                with Client(framing="mqtt", port=port, retain=True, client_id="keeper") as keeper:
                    keeper.write(mqtt="plant/level", type="u16", value=55)
                with Client(port=server.port, unit=1) as modbus:
                    modbus.write("coil", 0, type="bool", value=True)
                    got = {}
                    end = time.time() + 5
                    while len(got) < 2 and time.time() < end:
                        try:
                            m = box.receive(timeout_ms=100)
                            got[m.topic] = m.value
                        except ElkError:
                            pass
                    self.assertEqual(got, {"plant/go": True, "plant/speed": 42})
                    modbus.write("coil", 1, type="bool", value=True)
                    self.assertTrue(wait_for(lambda: pump.get_value("level") == 55))
                    ctx.remote_write("up", mqtt="plant/speed", value=7)
                    self.assertTrue(wait_for(lambda: box.receive(timeout_ms=500).value == 7))
                    with self.assertRaisesRegex(ElkError, "MQTT topic"):
                        ctx.remote_write("up", "holding", 0, 1)

    def test_a_publish_calls_a_function_and_its_reply_is_published(self):
        with elk.Context() as ctx:
            device = ctx.add_device(elk.ProtocolIds.device(1, "/plant"), "plant")
            device.add_endpoint("broker")
            device.add_point("level", ids=elk.ProtocolIds.point("holding", 0, "/level"), type="u16", value=5)
            device.add_function("hello", lambda call: b"hi " + call.mqtt.data, mqtt="/hello")
            device.add_function("set", mqtt="/set",
                                cases='(on (mqtt "up") (set! (holding 0) 9) (reply "done")) (on (mqtt "") (echo))')
            self.assertEqual([(f.name, f.modbus, f.mqtt) for f in device.info().functions],
                             [("hello", 0, "/hello"), ("set", 0, "/set")])
            server = ctx.serve(name="broker", framing=elk.Framing.MQTT, port=0).start()
            self.addCleanup(server.stop)
            with Client(framing="mqtt", port=server.port, timeout_ms=1000) as client:
                box = elk.Mailbox()
                for topic in ("plant/hello/response", "plant/set/response"):
                    client.subscribe(topic, box, type="string")
                for topic, sent, answer in (("plant/hello", "you", "hi you"), ("plant/set", "up", "done"),
                                            ("plant/set", "other", "other")):
                    client.write(mqtt=topic, type="string", value=sent)
                    message = box.receive(timeout_ms=2000)
                    self.assertEqual((message.topic, message.value), (topic + "/response", answer))
            self.assertEqual(device.get_value("level"), 9)

    def test_subscribe_is_for_a_remote_only(self):
        with self.assertRaisesRegex(ElkError, "for a remote"):
            Client(framing="mqtt", subscribe=True)


    def test_mqtt_remote_defaults_to_port_1883(self):
        with elk.Context() as ctx:
            self.assertEqual(ctx.add_remote("broker", framing="mqtt").address, "mqtt 127.0.0.1:1883")
            self.assertEqual(ctx.add_remote("other", framing="mqtt", port=1884).address,
                             "mqtt 127.0.0.1:1884")
        ctx = elk.Context.build(elk.BuildDesc(remotes=[elk.BuildRemote("broker", {"framing": "mqtt"})]))
        self.addCleanup(ctx.close)
        self.assertEqual(ctx.remote("broker").address, "mqtt 127.0.0.1:1883")


    def test_mqtt_remote_over_tls_defaults_to_port_8883(self):
        with elk.Context() as ctx:
            try:
                info = ctx.add_remote("broker", framing="mqtt", tls=True, tls_verify=False)
            except ElkError as e:
                if e.status == Status.UNSUPPORTED:
                    self.skipTest("the library is built without TLS")
                raise
            self.assertEqual(info.address, "mqtt 127.0.0.1:8883")
            with self.assertRaisesRegex(ElkError, "TLS settings do not load"):
                ctx.add_remote("other", framing="mqtt", tls=True, tls_ca_certificate="tests/tls/missing.pem")


class RemoteTest(unittest.TestCase):
    def plc(self):
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        dev = ctx.add_device(1, "plc")
        dev.add_point("holding", 5, "u16", 0)
        dev.add_point("input", 3, "u16", 1234)
        dev.add_endpoint("ep")
        endpoint = ctx.serve(link="tcp", port=0, name="ep").start()
        self.addCleanup(endpoint.close)
        port = endpoint.port
        return ctx, port

    def test_remote_state_and_actions(self):
        _, plc_port = self.plc()
        config = elk.load_config_text(CONFIG.format(port=plc_port, timeout=500))
        config.endpoints[0].options.port = 0	# any free port
        ctx = elk.Context.build(config)
        self.addCleanup(ctx.close)
        info = ctx.remote("plc")
        self.assertEqual((info.name, info.sent, info.unit_id), ("plc", 0, 1))
        self.assertEqual(info.address, f"tcp 127.0.0.1:{plc_port}")
        endpoint = ctx.endpoints[0].start()
        self.addCleanup(endpoint.close)
        port = endpoint.port

        with Client(port=port) as slave, Client(port=plc_port) as direct:
            self.assertEqual(slave.read("coil", 2, "bool", count=1, unit=1), [False])
            slave.write("coil", 0, "bool", True, unit=1)
            self.assertTrue(wait_for(lambda: direct.read("holding", 5, "u16", count=1, unit=1) == [7]))
            self.assertTrue(wait_for(lambda: slave.read("holding", 7, "u16", count=1, unit=1) == [1234]))
            self.assertTrue(wait_for(lambda: slave.read("coil", 2, "bool", count=1, unit=1) == [True]))
        info = ctx.remote("plc")
        self.assertTrue(info.ok)
        self.assertEqual((info.sent, info.replied, info.failed, info.dropped), (2, 2, 0, 0))
        self.assertIsNotNone(info.age_ms)
        self.assertEqual([r.name for r in ctx.remotes], ["plc"])

    def test_hooks_forward_to_the_plc(self):
        """What the actions of CONFIG do, from a device built in code with hooks."""
        _, plc_port = self.plc()
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        ctx.add_remote("plc", port=plc_port, timeout_ms=500)
        dev = ctx.add_device(1)
        dev.add_point("coil", 0, "bool", 0)
        dev.add_point("holding", 7, "u16", 0)
        dev.add_endpoint("ep")

        def written(access):
            if access.space == elk.Space.COIL and access.address == 0 and access.values[0]:
                ctx.remote_write("plc", "holding", 5, 7)
                ctx.remote_read("plc", "input", 3, dev, "holding-7")

        dev.set_written_hook(written)
        endpoint = ctx.serve(link="tcp", port=0, name="ep").start()
        self.addCleanup(endpoint.close)
        port = endpoint.port
        with Client(port=port) as slave, Client(port=plc_port) as direct:
            start = time.time()
            slave.write("coil", 0, "bool", True, unit=1)
            self.assertLess(time.time() - start, 0.15)
            self.assertTrue(wait_for(lambda: direct.read("holding", 5, "u16", count=1, unit=1) == [7]))
            self.assertTrue(wait_for(lambda: slave.read("holding", 7, "u16", count=1, unit=1) == [1234]))
        self.assertEqual(ctx.remote("plc").replied, 2)

    def test_callbacks_forward_to_the_plc(self):
        """What the actions of CONFIG do, from a device built in code with on_write callbacks."""
        _, plc_port = self.plc()
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        ctx.add_remote("plc", port=plc_port, timeout_ms=500)
        dev = ctx.add_device(1)
        dev.add_endpoint("ep")

    
    def test_host_request_errors(self):
        with elk.Context() as ctx, elk.Context() as other:
            ctx.add_remote("plc", port=4242)
            dev = ctx.add_device(1)
            dev.add_point("holding", 7, "u16", 0)
            stranger = other.add_device(1)
            stranger.add_point("holding", 7, "u16", 0)
            with self.assertRaisesRegex(ElkError, "nope"):
                ctx.remote_write("nope", "holding", 1, 1)
            with self.assertRaises(ElkError):
                ctx.remote_write("plc", "input", 1, 1)
            with self.assertRaises(ElkError):
                ctx.remote_write("plc", "holding", 1, 70000)
            with self.assertRaises(ElkError):
                ctx.remote_read("plc", "coil", 1, dev, "holding-7")
            with self.assertRaises(ElkError):
                ctx.remote_read("plc", "input", 1, dev, "holding-8")
            with self.assertRaises(ElkError):
                ctx.remote_read("plc", "input", 1, stranger, "holding-7")
            self.assertEqual(ctx.remote("plc").sent + ctx.remote("plc").queued, 0)

    def test_host_requests_carry_typed_values(self):
        """A 32-bit integer and a float take two registers, laid out by the type and the orders."""
        plc = elk.Context()
        self.addCleanup(plc.close)
        pdev = plc.add_device(1, "plc")
        pdev.add_point("holding", 10, "u32", 0)
        pdev.add_point("holding", 20, "f32", 0.0, word_order="low-first")
        pdev.add_point("holding", 30, "s16", 0)
        pdev.add_point("coil", 5, "bool", 0)
        pdev.add_endpoint("ep")
        endpoint = plc.serve(link="tcp", port=0, name="ep").start()
        self.addCleanup(endpoint.close)
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        ctx.add_remote("plc", port=endpoint.port, timeout_ms=500)
        local = ctx.add_device(2)
        local.add_point("holding", 1, "u32", 0)
        local.add_point("holding", 3, "f32", 0.0)
        local.add_endpoint("lep")  # the context's own endpoint is what steps the remote
        own = ctx.serve(link="tcp", port=0, name="lep").start()
        self.addCleanup(own.close)
        ctx.remote_write("plc", "holding", 10, 305419896, type="u32")
        ctx.remote_write("plc", "holding", 20, 1.5, type="f32", word_order="low-first")
        ctx.remote_write("plc", "holding", 30, -7, type="s16")
        ctx.remote_write("plc", "coil", 5, True)
        self.assertTrue(wait_for(lambda: pdev.get_value("coil-5") == 1.0))
        self.assertEqual(pdev.get_value("holding-10"), 305419896.0)
        self.assertEqual(pdev.get_value("holding-20"), 1.5)
        self.assertEqual(pdev.get_value("holding-30"), -7.0)
        ctx.remote_read("plc", "holding", 10, local, "holding-1", type="u32")
        ctx.remote_read("plc", "holding", 20, local, "holding-3", type="f32", word_order="low-first")
        self.assertTrue(wait_for(lambda: local.get_value("holding-1") == 305419896.0))
        self.assertTrue(wait_for(lambda: local.get_value("holding-3") == 1.5))
        with self.assertRaises(ElkError):
            ctx.remote_write("plc", "holding", 30, 40000, type="s16")
        with self.assertRaises(ElkError):
            ctx.remote_write("plc", "holding", 10, 1.5, type="u32")
        with self.assertRaises(ElkError):
            ctx.remote_write("plc", "holding", 10, "text", type="string")

    def test_host_request_errors(self):
        with elk.Context() as ctx, elk.Context() as other:
            ctx.add_remote("plc", port=4242)
            dev = ctx.add_device(1)
            dev.add_point("holding", 7, "u16", 0)
            stranger = other.add_device(1)
            stranger.add_point("holding", 7, "u16", 0)
            with self.assertRaisesRegex(ElkError, "nope"):
                ctx.remote_write("nope", "holding", 1, 1)
            with self.assertRaises(ElkError):
                ctx.remote_write("plc", "input", 1, 1)
            with self.assertRaises(ElkError):
                ctx.remote_write("plc", "holding", 1, 70000)
            with self.assertRaises(ElkError):
                ctx.remote_read("plc", "coil", 1, dev, "holding-7")
            with self.assertRaises(ElkError):
                ctx.remote_read("plc", "input", 1, dev, "holding-8")
            with self.assertRaises(ElkError):
                ctx.remote_read("plc", "input", 1, stranger, "holding-7")
            self.assertEqual(ctx.remote("plc").sent + ctx.remote("plc").queued, 0)

    def test_errors(self):
        with elk.Context() as ctx:
            ctx.add_remote("plc", port=4242)
            with self.assertRaises(ElkError):
                ctx.add_remote("plc", port=4242)
            with self.assertRaises(ElkError):
                ctx.add_remote("bad name", port=4242)
            with self.assertRaises(ElkError) as raised:
                ctx.add_remote("named", address="plc.example", port=4242)
            self.assertIn("IP address", str(raised.exception))
            with self.assertRaises(ElkError):
                ctx.add_remote("serial", link="serial", framing="rtu")
            with self.assertRaises(ElkError):
                ctx.remote("nope")
            self.assertEqual(len(ctx.remotes), 1)

    def test_rs485_options(self):
        with elk.Context() as ctx:
            with self.assertRaises(ElkError):
                ctx.add_remote("tcp", port=4242, rs485=elk.Rs485Options("kernel"))
            with self.assertRaises(ElkError):
                ctx.add_remote("late", link="serial", framing="rtu", path="/dev/ttyUSB0",
                               rs485=elk.Rs485Options("kernel", rts_delay_before_us=100001))
            ctx.add_remote("ok", link="serial", framing="rtu", path="/dev/ttyUSB0",
                           rs485=elk.Rs485Options(elk.Rs485.KERNEL, rts_active_low=True,
                                                     rts_delay_after_us=2000))
            self.assertEqual(len(ctx.remotes), 1)
            ctx.add_remote("manual", link="serial", framing="ascii", path="/dev/ttyUSB1",
                           rs485=elk.Rs485Options("rts", rts_delay_after_us=500, set_rts=lambda transmit: None))
            self.assertEqual(len(ctx.remotes), 2)
            with self.assertRaises(ElkError):
                ctx.add_remote("bad", link="serial", framing="ascii", path="/dev/ttyUSB2",
                               rs485=elk.Rs485Options("off", set_rts=lambda transmit: None))

    def test_a_dead_plc_shows_in_the_state(self):
        config = elk.load_config_text(CONFIG.format(port=free_port(), timeout=200))
        config.endpoints[0].options.port = 0	# any free port
        ctx = elk.Context.build(config)
        self.addCleanup(ctx.close)
        endpoint = ctx.endpoints[0].start()
        self.addCleanup(endpoint.close)
        port = endpoint.port
        with Client(port=port) as slave:
            start = time.time()
            slave.write("coil", 0, "bool", True, unit=1)
            self.assertLess(time.time() - start, 0.15)
            self.assertTrue(wait_for(lambda: ctx.remote("plc").failed >= 2))
        info = ctx.remote("plc")
        self.assertFalse(info.ok)
        self.assertIn("connect", info.last_error)


class GatewayTest(unittest.TestCase):
    def test_gateway_forwards_every_function_code(self):
        plc = elk.Context()
        self.addCleanup(plc.close)
        real = plc.add_device(1, "plc")
        real.add_point("holding", 3, "u16", 77)
        real.add_endpoint("ep")
        endpoint = plc.serve(link="tcp", port=0, name="ep").start()
        self.addCleanup(endpoint.close)
        plc_port = endpoint.port

        ctx = elk.Context()
        self.addCleanup(ctx.close)
        ctx.add_remote("plc", port=plc_port, timeout_ms=500)
        dev = ctx.add_device(5, "gw")
        dev.set_gateway("plc", 1)
        dev.add_endpoint("ep")
        info = dev.info()
        self.assertEqual((info.gateway, info.gateway_unit), ("plc", 1))
        with self.assertRaises(ElkError):
            dev.add_point("holding", 0, "u16", 0)
        with self.assertRaises(ElkError):
            dev.add_function("fn", lambda call: b"", modbus=0x41)
        endpoint = ctx.serve(link="tcp", port=0, name="ep").start()
        self.addCleanup(endpoint.close)
        port = endpoint.port

        with Client(port=port) as client:
            self.assertEqual(client.read("holding", 3, "u16", count=1, unit=5), [77])
            self.assertEqual(client.request(8, b"\x00\x00\x12\x34", unit=5), b"\x00\x00\x12\x34")
            with self.assertRaises(ElkError):
                client.read("holding", 99, "u16", count=1, unit=5)   # the PLC's exception 02
        self.assertEqual(ctx.remote("plc").sent, 3)

        dev.set_gateway(None)
        self.assertIsNone(dev.info().gateway)
        dev.add_point("holding", 0, "u16", 0)

    def test_gateway_errors(self):
        with elk.Context() as ctx:
            ctx.add_remote("plc", port=4242)
            dev = ctx.add_device(1, "d")
            with self.assertRaises(ElkError) as raised:
                dev.set_gateway("nope")
            self.assertIn("nope", str(raised.exception))
            dev.add_point("holding", 0, "u16", 0)
            with self.assertRaises(ElkError):
                dev.set_gateway("plc")


if __name__ == "__main__":
    unittest.main()
