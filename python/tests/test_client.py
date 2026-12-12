"""elk.Client against an endpoint of the same process, started on a background thread."""
import os
import socket
import struct
import threading
import time
import unittest

import elk
from elk import Client, ElkError, ModbusException, Status


def free_port(kind=socket.SOCK_STREAM):
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class StubBroker:
    """A minimal MQTT 3.1.1 broker on a thread: CONNACK, SUBACK with a retained message, UNSUBACK, PINGRESP; records PUBLISH."""

    def __init__(self, retained):
        self.retained, self.published, self.client_ids, self.conn = dict(retained), [], [], None
        self.retain_flags, self.credentials = [], []
        self.sock = socket.socket()
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.port = self.sock.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()

    def close(self):
        self.sock.close()

    def push(self, topic, payload):
        """Publishes to the connected client, as a broker does when another client publishes."""
        t, v = topic.encode(), payload.encode()
        self.conn.sendall(self._frame(0x30, struct.pack(">H", len(t)) + t + v))

    def _accept(self):
        while True:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    @staticmethod
    def _packet(conn):
        head = conn.recv(1)
        if not head:
            return None
        n, mult = 0, 1
        while True:
            b = conn.recv(1)[0]
            n += (b & 0x7F) * mult
            mult *= 128
            if not b & 0x80:
                break
        body = b""
        while len(body) < n:
            body += conn.recv(n - len(body))
        return head[0], body

    @staticmethod
    def _frame(first, body):
        return bytes([first, len(body)]) + body

    def _serve(self, conn):
        self.conn = conn
        with conn:
            while True:
                p = self._packet(conn)
                if p is None:
                    return
                kind, body = p[0] & 0xF0, p[1]
                if kind == 0x10:
                    n = struct.unpack(">H", body[10:12])[0]
                    self.client_ids.append(body[12:12 + n].decode())
                    at, creds = 12 + n, []
                    for flag in (0x80, 0x40):
                        if body[7] & flag:
                            m = struct.unpack(">H", body[at:at + 2])[0]
                            creds.append(body[at + 2:at + 2 + m].decode())
                            at += 2 + m
                    self.credentials.append(tuple(creds))
                    conn.sendall(self._frame(0x20, b"\x00\x00"))
                elif kind == 0x30:
                    n = struct.unpack(">H", body[:2])[0]
                    self.published.append((body[2:2 + n].decode(), body[2 + n:].decode()))
                    self.retain_flags.append(bool(p[0] & 1))
                elif kind == 0x80:
                    n = struct.unpack(">H", body[2:4])[0]
                    topic = body[4:4 + n].decode()
                    conn.sendall(self._frame(0x90, body[:2] + b"\x00"))
                    for name, payload in self.retained.items():
                        if name == topic or (topic.endswith("/#") and name.startswith(topic[:-1])):
                            t, v = name.encode(), payload.encode()
                            conn.sendall(self._frame(0x30, struct.pack(">H", len(t)) + t + v))
                elif kind == 0xA0:
                    conn.sendall(self._frame(0xB0, body[:2]))
                elif kind == 0xC0:
                    conn.sendall(self._frame(0xD0, b""))


class ClientTest(unittest.TestCase):
    def serve(self, transport="tcp"):
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        dev = ctx.add_device(1, "client-test")
        for i in range(10):
            dev.add_point("holding", i, "u16", 100 + i)
        for i in range(4):
            dev.add_point("input", i, "u16", 200 + i)
        for i in range(16):
            dev.add_point("coil", i, "bool", i & 1)
        for i in range(8):
            dev.add_point("discrete", i, "bool", 1 - (i & 1))
        dev.add_point("holding", 20, "u16", 0x00F0)
        dev.add_file_record(1, 0, [10, 11, 12, 13, 14])
        dev.add_fifo(100, [0x1234, 0x5678, 42])
        dev.add_canopen_object(5, 0x2000, 0, b"\xDE\xAD\xBE\xEF")
        dev.add_function("reverse", lambda call: call.modbus.data[::-1], modbus=0x41)
        dev.add_function("refusing", lambda call: 5, modbus=0x43)
        dev.add_function("silent", lambda call: None, modbus=0x42)
        dev.add_endpoint("ep")
        endpoint = ctx.serve(transport=transport, port=0, id="ep").start()
        self.addCleanup(endpoint.close)
        return endpoint.port

    def test_every_call_in_every_network_mode(self):
        for transport in ("tcp", "udp", "rtu-tcp", "rtu-udp", "ascii-tcp", "ascii-udp"):
            with self.subTest(transport=transport):
                port = self.serve(transport)
                with Client(transport=transport, port=port, timeout_ms=500) as c:
                    self.assertEqual(c.read_holding_registers(0, 3), [100, 101, 102])
                    self.assertEqual(c.read_input_registers(1, 2), [201, 202])
                    self.assertEqual(c.read_coils(0, 4), [False, True, False, True])
                    self.assertEqual(c.read_discrete_inputs(0, 3), [True, False, True])
                    c.write_coil(0, True)
                    self.assertEqual(c.read_coils(0, 2), [True, True])
                    c.write_register(0, 0xBEEF)
                    self.assertEqual(c.read_holding_registers(0, 1), [0xBEEF])
                    c.write_coils(2, [True, False, True])
                    self.assertEqual(c.read_coils(2, 3), [True, False, True])
                    c.write_registers(5, [1, 2, 3])
                    self.assertEqual(c.read_holding_registers(5, 3), [1, 2, 3])
                    c.mask_write_register(20, 0x00FF, 0x0F00)
                    self.assertEqual(c.read_holding_registers(20, 1), [0x0FF0])
                    self.assertEqual(c.read_write_registers(5, 2, 5, [7, 8]), [7, 8])
                    self.assertIsInstance(c.read_device_identification().objects, dict)
                    self.assertEqual(c.request(0x41, b"\x01\x02\x03"), b"\x03\x02\x01")

    def test_mqtt_client_retains_what_it_publishes_only_when_asked(self):
        broker = StubBroker({})
        self.addCleanup(broker.close)
        with Client(transport="mqtt", port=broker.port, timeout_ms=2000) as c:
            c.write(mqtt="plant/a", type="u16", value=1)
        with Client(transport="mqtt", port=broker.port, timeout_ms=2000, retain=True) as c:
            c.write(mqtt="plant/b", type="u16", value=2)
        self.assertEqual(broker.retain_flags, [False, True])

    def test_mqtt_client_sends_its_credentials(self):
        broker = StubBroker({})
        self.addCleanup(broker.close)
        with Client(transport="mqtt", port=broker.port, timeout_ms=2000, username="operator", password="s3cret") as c:
            c.write(mqtt="plant/a", type="u16", value=1)
        with Client(transport="mqtt", port=broker.port, timeout_ms=2000) as c:
            c.write(mqtt="plant/a", type="u16", value=1)
        self.assertEqual(broker.credentials, [("operator", "s3cret"), ()])
        with self.assertRaises(ElkError):
            Client(transport="mqtt", port=broker.port, password="no user")

    def test_mqtt_client_tls_fails_against_a_plain_broker(self):
        broker = StubBroker({"plant/a": "1"})
        self.addCleanup(broker.close)
        with self.assertRaises(ElkError):
            with Client(transport="mqtt", port=broker.port, timeout_ms=500, tls=True,
                        tls_ca_file="tests/tls/ca.pem") as c:
                c.read(mqtt="plant/a", type="u16")

    def test_remaining_calls_in_every_network_mode(self):
        for transport in ("tcp", "udp", "rtu-tcp", "rtu-udp", "ascii-tcp", "ascii-udp"):
            with self.subTest(transport=transport):
                port = self.serve(transport)
                with Client(transport=transport, port=port, timeout_ms=500) as c:
                    self.assertEqual(c.read_exception_status(), 0)
                    self.assertEqual(c.diagnostics(0x0000, b"\xAB\xCD\xEF\x01\x23\x45"), b"\xAB\xCD\xEF\x01\x23\x45")
                    self.assertEqual(c.diagnostics(0x000A, b"\0\0"), b"\0\0")
                    with self.assertRaises(ModbusException) as cm:
                        c.diagnostics(0x0003, b"\x0A\0")
                    self.assertEqual(cm.exception.code, 3)
                    self.assertEqual(c.get_comm_event_counter().status, 0)
                    log = c.get_comm_event_log()
                    self.assertEqual((log.status, log.events), (0, b""))
                    self.assertEqual(c.report_server_id(), b"\x00\xFF")
                    self.assertEqual(c.read_file_records([(1, 0, 2), (1, 4, 1)]), [[10, 11], [14]])
                    c.write_file_records([(1, 1, [0xAAAA, 0xBBBB])])
                    self.assertEqual(c.read_file_records([(1, 0, 3)]), [[10, 0xAAAA, 0xBBBB]])
                    with self.assertRaises(ModbusException) as cm:
                        c.read_file_records([(9, 0, 1)])
                    self.assertEqual(cm.exception.code, 2)
                    self.assertEqual(c.read_fifo(100), [0x1234, 0x5678, 42])
                    with self.assertRaises(ModbusException):
                        c.read_fifo(101)
                    read = bytes([0, 0, 5, 0x20, 0, 0, 0, 0, 0, 4])
                    reply = c.canopen_request(read)
                    self.assertEqual(reply[0], 0)
                    self.assertEqual(reply[-4:], b"\xDE\xAD\xBE\xEF")
                    with self.assertRaises(ModbusException) as cm:
                        c.canopen_request(bytes([0, 0, 6, 0x20, 0, 0, 0, 0, 0, 4]))
                    self.assertEqual(cm.exception.code, 255)
                    self.assertEqual(cm.exception.data[0], 0xFF)
                    self.assertEqual(cm.exception.data[3:5], b"\x0D\xCE")
                    ident = c.read_device_identification(4, 0)
                    self.assertEqual(ident.conformity, 0x81)
                    self.assertEqual(ident.objects, {0: b"elk"})
                    self.assertEqual(set(c.read_device_identification(read_code=3).objects) >= {0, 1, 2}, True)
                    with self.assertRaises(ElkError):
                        c.read_device_identification(read_code=7)

    def test_client_options_object_and_positional_fields(self):
        port = self.serve_typed()
        options = elk.ClientOptions(port=port, timeout_ms=500)
        with Client(options, unit=1) as c, Client("tcp", "127.0.0.1", port, timeout_ms=500) as d:
            self.assertEqual(c.read("holding", 0, "s16"), -5)
            self.assertEqual(d.read("holding", 0, "s16"), -5)
        with self.assertRaises(ElkError):
            Client(options, timeout_ms=1)                 # a ClientOptions and keywords
        with self.assertRaises(TypeError):
            Client(no_such_setting=1)

    def test_host_names_and_open_errors(self):
        port = self.serve()
        with Client(address="localhost", port=port) as c:
            self.assertEqual(c.read_holding_registers(0, 1), [100])
        c = Client(address="no-such-host.invalid", port=port)
        with self.assertRaisesRegex(ElkError, "no-such-host.invalid"):
            c.connect()
        c.close()
        with self.assertRaises(ElkError):
            Client(address="bad host!")
        with self.assertRaises(ElkError):
            Client(transport="udp", tls=True)

    def test_byte_timeout(self):
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        listener.listen(2)
        self.addCleanup(listener.close)

        def serve(stall):
            conn, _ = listener.accept()
            with conn:
                head = conn.recv(12)
                reply = struct.pack(">HHHBBBH", struct.unpack(">H", head[:2])[0], 0, 5, head[6], 3, 2, 42)
                conn.sendall(reply[:8])
                time.sleep(stall)
                try:
                    conn.sendall(reply[8:])
                    conn.recv(1)
                except OSError:
                    pass

        port = listener.getsockname()[1]
        t = threading.Thread(target=serve, args=(0.6,))
        t.start()
        with Client(port=port, timeout_ms=3000, byte_timeout_ms=100) as c:
            started = time.monotonic()
            with self.assertRaisesRegex(ElkError, "stalled") as cm:
                c.read_holding_registers(0, 1)
            self.assertEqual(cm.exception.status, Status.TIMEOUT)
            self.assertLess(time.monotonic() - started, 0.5)
        t.join()
        t = threading.Thread(target=serve, args=(0.2,))
        t.start()
        with Client(port=port, timeout_ms=3000) as c:
            self.assertEqual(c.read_holding_registers(0, 1), [42])
        t.join()

    def test_tls(self):
        try:
            Client(tls=True, tls_ca_file="tests/tls/ca.pem")
        except ElkError as e:
            if e.status == Status.UNSUPPORTED:
                self.skipTest("the library is built without TLS")
            raise
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        dev = ctx.add_device(1)
        dev.add_point("holding", 0, "u16", 77)
        dev.add_endpoint("ep")
        endpoint = ctx.serve(port=0, id="ep", tls_enabled=True, tls_certificate="tests/tls/server.pem",
                           tls_private_key="tests/tls/server.key", tls_ca_certificate="tests/tls/ca.pem",
                           tls_require_client_certificate=True).start()
        self.addCleanup(endpoint.close)
        port = endpoint.port
        with Client(port=port, tls=True, tls_ca_file="tests/tls/ca.pem", tls_cert_file="tests/tls/client.pem",
                    tls_key_file="tests/tls/client.key") as c:
            self.assertEqual(c.read_holding_registers(0, 1), [77])
        with Client(port=port, tls=True, tls_ca_file="tests/tls/ca.pem", tls_cert_file="tests/tls/client.pem",
                    tls_key_file="tests/tls/client.key", tls_server_name="wrong.example") as c:
            with self.assertRaisesRegex(ElkError, "hostname mismatch"):
                c.read_holding_registers(0, 1)
        with Client(port=port, tls=True, tls_ca_file="tests/tls/ca.pem") as c:
            with self.assertRaises(ElkError) as cm:
                c.read_holding_registers(0, 1)
            self.assertEqual(cm.exception.status, Status.IO)

    def test_exception_timeout_and_arguments(self):
        port = self.serve()
        with Client(port=port, timeout_ms=150, retries=1) as c:
            with self.assertRaises(ModbusException) as cm:
                c.read_holding_registers(5000, 1)
            self.assertEqual(cm.exception.code, 2)
            self.assertEqual(cm.exception.status, Status.EXCEPTION)
            self.assertIsInstance(cm.exception, ElkError)
            with self.assertRaises(ModbusException) as cm:
                c.read_holding_registers(0, 1, unit=9)
            self.assertEqual(cm.exception.code, 11)
            with self.assertRaises(ModbusException) as cm:
                c.request(0x43)
            self.assertEqual(cm.exception.code, 5)
            with self.assertRaises(ElkError) as cm:
                c.request(0x42)
            self.assertEqual(cm.exception.status, Status.TIMEOUT)
            self.assertEqual(c.read_holding_registers(1, 1), [101])  # reconnected after the timeout
            with self.assertRaises(ElkError):
                c.read_holding_registers(0, 0)
            with self.assertRaises(ElkError):
                c.read_holding_registers(70000, 1)
            with self.assertRaises(ElkError):
                c.write_register(0, 70000)

    def test_rs485(self):
        self.assertEqual(elk.Rs485.KERNEL, 1)
        with self.assertRaises(ElkError) as cm:
            Client(rs485=elk.Rs485Options("kernel"))  # tcp is not a serial mode
        self.assertEqual(cm.exception.status, Status.INVALID)
        with self.assertRaises(ElkError):
            Client(transport="rtu-device", path="/dev/ttyUSB0",
                   rs485=elk.Rs485Options("kernel", rts_delay_after_us=100001))
        with self.assertRaises(ElkError):
            Client(transport="rtu-device", path="/dev/ttyUSB0", rs485=elk.Rs485Options("manual"))
        Client(transport="rtu-device", path="/dev/ttyUSB0", rs485=elk.Rs485Options("off", rts_active_low=True)).close()

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a PTY")
    def test_rs485_refused_by_a_pty(self):
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        path = os.ttyname(slave)
        # A PTY has no RS-485 driver: the first call fails with the serial error class.
        with Client(transport="ascii-device", path=path, baud=19200, timeout_ms=200,
                    rs485=elk.Rs485Options(elk.Rs485.KERNEL, rts_delay_before_us=1500)) as c:
            with self.assertRaisesRegex(ElkError, "RS-485") as cm:
                c.connect()
            self.assertEqual(cm.exception.status, Status.IO)

    def test_rs485_rts_client(self):
        calls = []
        with self.assertRaises(ElkError):  # a callback only goes with the rts mode
            Client(transport="rtu-device", path="/dev/ttyUSB0",
                   rs485=elk.Rs485Options("kernel", set_rts=calls.append))
        with self.assertRaises(ElkError):
            Client(rs485=elk.Rs485Options("rts"))  # tcp is not a serial mode
        Client(transport="rtu-device", path="/dev/ttyUSB0",
               rs485=elk.Rs485Options("rts", rts_delay_before_us=500, set_rts=calls.append)).close()
        self.assertEqual(calls, [])  # nothing is opened before the first call

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a PTY")
    def test_rs485_rts_callback_brackets_a_request(self):
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        events = []
        received = bytearray()

        def peer():
            deadline = time.monotonic() + 3
            while len(received) < 8 and time.monotonic() < deadline:
                try:
                    received.extend(os.read(master, 64))
                except BlockingIOError:
                    time.sleep(0.0005)

        import fcntl
        fcntl.fcntl(master, fcntl.F_SETFL, fcntl.fcntl(master, fcntl.F_GETFL) | os.O_NONBLOCK)
        thread = threading.Thread(target=peer)
        with Client(transport="rtu-device", path=os.ttyname(slave), baud=19200, timeout_ms=150,
                    rs485=elk.Rs485Options("rts", rts_delay_before_us=3000, rts_delay_after_us=2000,
                                              set_rts=lambda t: events.append((t, time.monotonic())))) as c:
            c.connect()
            self.assertEqual([e[0] for e in events], [False])
            thread.start()
            with self.assertRaises(ElkError) as cm:  # nobody answers
                c.read_holding_registers(0, 1)
            thread.join()
            self.assertEqual(cm.exception.status, Status.TIMEOUT)
        self.assertEqual([e[0] for e in events], [False, True, False])
        self.assertEqual(len(received), 8)
        air = 8 * 10 / 19200
        self.assertGreaterEqual(events[2][1] - events[1][1], 0.005 + air - 0.0005)

    def test_open_errors_and_closed_client(self):
        with self.assertRaisesRegex(ElkError, "not an ip"):
            Client(address="not an ip")
        with self.assertRaises(ElkError):
            Client(transport="rtu-pty")
        c = Client(port=free_port())
        with self.assertRaises(ElkError) as cm:
            c.connect()
        self.assertEqual(cm.exception.status, Status.IO)
        c.close()
        c.close()
        with self.assertRaisesRegex(ElkError, "closed"):
            c.read_coils(0, 1)

    def test_default_unit(self):
        port = self.serve()
        with Client(port=port, unit=9) as c:
            with self.assertRaises(ModbusException):
                c.read_holding_registers(0, 1)
            self.assertEqual(c.read_holding_registers(0, 1, unit=1), [100])


    def serve_typed(self):
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        dev = ctx.add_device(1, "typed")
        dev.add_point("holding", 0, "s16", -5)
        dev.add_point("holding", 1, "u32", 70000)
        dev.add_point("holding", 3, "f32", 1.5)
        dev.add_point("holding", 5, "u64", 9007199254740993)
        dev.add_point("holding", 9, "s64", -9007199254740993)
        dev.add_point("holding", 13, "string", length=4, text="hello")
        dev.add_point("holding", 20, "u32", 123456, word_order="low-first")
        dev.add_point("coil", 0, "bool", 1)
        dev.add_point("input", 0, "u16", 77)
        dev.add_endpoint("ep")
        endpoint = ctx.serve(port=0, id="ep").start()
        self.addCleanup(endpoint.close)
        return endpoint.port

    def test_read_and_write_values(self):
        with Client(port=self.serve_typed(), timeout_ms=500) as c:
            self.assertEqual(c.read("holding", 0, "s16"), -5)
            self.assertEqual(c.read("holding", 1, "u32"), 70000)
            self.assertEqual(c.read("holding", 3, "f32"), 1.5)
            self.assertEqual(c.read("holding", 5, "u64"), 9007199254740993)  # exact above 2**53
            self.assertEqual(c.read("holding", 9, "s64"), -9007199254740993)
            self.assertEqual(c.read("holding", 13, "string", length=4), "hello")
            self.assertEqual(c.read("holding", 20, "u32", word_order="low-first"), 123456)
            self.assertIs(c.read("coil", 0, "bool"), True)
            self.assertEqual(c.read("input", 0, "u16"), 77)
            c.write("holding", 0, "s16", -1234)
            self.assertEqual(c.read("holding", 0, "s16"), -1234)
            c.write("holding", 5, "u64", 2 ** 64 - 1)
            self.assertEqual(c.read("holding", 5, "u64"), 2 ** 64 - 1)
            c.write("holding", 9, "s64", -2 ** 63)
            self.assertEqual(c.read("holding", 9, "s64"), -2 ** 63)
            c.write("holding", 3, "f32", -0.5)
            self.assertEqual(c.read("holding", 3, "f32"), -0.5)
            c.write("holding", 3, "f32", 7)  # an int into a float type
            self.assertEqual(c.read("holding", 3, "f32"), 7.0)
            c.write("holding", 0, "s16", 42.0)  # a whole float into an integer type
            self.assertEqual(c.read("holding", 0, "s16"), 42)
            c.write("holding", 13, "string", "ab", length=4)
            self.assertEqual(c.read("holding", 13, "string", length=4), "ab")
            c.write("coil", 0, "bool", False)
            self.assertIs(c.read("coil", 0, "bool"), False)

    def test_read_and_write_refuse_what_does_not_fit(self):
        with Client(port=self.serve_typed(), timeout_ms=500) as c:
            for args in (("holding", 0, "s16", 32768), ("holding", 0, "s16", 1.5),
                         ("holding", 1, "u32", -1), ("holding", 0, "s16", True),
                         ("holding", 0, "s16", "1"), ("input", 0, "u16", 1),
                         ("coil", 0, "bool", 1), ("holding", 0, "s16", None),
                         ("holding", 0, "s16", float("nan"))):
                with self.subTest(args=args):
                    with self.assertRaises(ElkError):
                        c.write(*args)
            self.assertEqual(c.read("holding", 0, "s16"), -5)  # nothing was sent
            with self.assertRaises(ElkError):
                c.read("holding", 0, "bool")
            with self.assertRaises(ElkError):
                c.read("holding", 13, "string", length=0)
            with self.assertRaises(ModbusException) as raised:
                c.read("holding", 5000, "u16")
            self.assertEqual(raised.exception.code, 2)


    def test_mqtt_client_reads_retained_values_and_writes(self):
        broker = StubBroker({"plant/flag": "true", "plant/count": "70000", "plant/big": "18446744073709551615",
                             "plant/temp": "21.5", "plant/name": "boiler"})
        self.addCleanup(broker.close)
        with Client(transport="mqtt", port=broker.port, timeout_ms=2000, client_id="py-client") as c:
            self.assertIs(c.read(mqtt="plant/flag", type="bool"), True)
            self.assertEqual(c.read(mqtt="plant/count", type="u32"), 70000)
            self.assertEqual(c.read(mqtt="plant/big", type="u64"), 2 ** 64 - 1)
            self.assertEqual(c.read(mqtt="plant/temp", type="f32"), 21.5)
            self.assertEqual(c.read(mqtt="plant/name", type="string"), "boiler")
            with self.assertRaises(ElkError) as raised:
                c.read(mqtt="plant/missing", type="u16")
            self.assertEqual(raised.exception.status, Status.NO_VALUE)
            c.write(mqtt="plant/set/flag", type="bool", value=False)
            c.write(mqtt="plant/set/offset", type="s32", value=-70000)
            c.write(mqtt="plant/set/temp", type="f32", value=0.1)
            c.write(mqtt="plant/set/name", type="string", value="pump 2")
            with self.assertRaises(ElkError):
                c.write(mqtt="plant/set/x", type="u16", value=65536)
            with self.assertRaises(ElkError):
                c.read("holding", 0)                                  # a Modbus target on an MQTT client
            with self.assertRaises(ElkError):
                c.read("holding", 0, mqtt="plant/flag", type="bool")  # both a Modbus and an MQTT target
            with self.assertRaises(ElkError):
                c.read_holding_registers(0, 1)                    # a Modbus call on an MQTT client
        self.assertEqual(broker.client_ids, ["py-client"])
        self.assertEqual(broker.published, [("plant/set/flag", "false"), ("plant/set/offset", "-70000"),
                                            ("plant/set/temp", "0.1"), ("plant/set/name", "pump 2")])

    def test_remaining_calls_in_every_network_mode(self):
        for transport in ("tcp", "udp", "rtu-tcp", "rtu-udp", "ascii-tcp", "ascii-udp"):
            with self.subTest(transport=transport):
                port = self.serve(transport)
                with Client(transport=transport, port=port, timeout_ms=500) as c:
                    self.assertEqual(c.read_exception_status(), 0)
                    self.assertEqual(c.diagnostics(0x0000, b"\xAB\xCD\xEF\x01\x23\x45"), b"\xAB\xCD\xEF\x01\x23\x45")
                    self.assertEqual(c.diagnostics(0x000A, b"\0\0"), b"\0\0")
                    with self.assertRaises(ModbusException) as cm:
                        c.diagnostics(0x0003, b"\x0A\0")
                    self.assertEqual(cm.exception.code, 3)
                    self.assertEqual(c.get_comm_event_counter().status, 0)
                    log = c.get_comm_event_log()
                    self.assertEqual((log.status, log.events), (0, b""))
                    self.assertEqual(c.report_server_id(), b"\x00\xFF")
                    self.assertEqual(c.read_file_records([(1, 0, 2), (1, 4, 1)]), [[10, 11], [14]])
                    c.write_file_records([(1, 1, [0xAAAA, 0xBBBB])])
                    self.assertEqual(c.read_file_records([(1, 0, 3)]), [[10, 0xAAAA, 0xBBBB]])
                    with self.assertRaises(ModbusException) as cm:
                        c.read_file_records([(9, 0, 1)])
                    self.assertEqual(cm.exception.code, 2)
                    self.assertEqual(c.read_fifo(100), [0x1234, 0x5678, 42])
                    with self.assertRaises(ModbusException):
                        c.read_fifo(101)
                    read = bytes([0, 0, 5, 0x20, 0, 0, 0, 0, 0, 4])
                    reply = c.canopen_request(read)
                    self.assertEqual(reply[0], 0)
                    self.assertEqual(reply[-4:], b"\xDE\xAD\xBE\xEF")
                    with self.assertRaises(ModbusException) as cm:
                        c.canopen_request(bytes([0, 0, 6, 0x20, 0, 0, 0, 0, 0, 4]))
                    self.assertEqual(cm.exception.code, 255)
                    self.assertEqual(cm.exception.data[0], 0xFF)
                    self.assertEqual(cm.exception.data[3:5], b"\x0D\xCE")
                    ident = c.read_device_identification(4, 0)
                    self.assertEqual(ident.conformity, 0x81)
                    self.assertEqual(ident.objects, {0: b"elk"})
                    self.assertEqual(set(c.read_device_identification(read_code=3).objects) >= {0, 1, 2}, True)
                    with self.assertRaises(ElkError):
                        c.read_device_identification(read_code=7)

    def test_host_names_and_open_errors(self):
        port = self.serve()
        with Client(address="localhost", port=port) as c:
            self.assertEqual(c.read_holding_registers(0, 1), [100])
        c = Client(address="no-such-host.invalid", port=port)
        with self.assertRaisesRegex(ElkError, "no-such-host.invalid"):
            c.connect()
        c.close()
        with self.assertRaises(ElkError):
            Client(address="bad host!")
        with self.assertRaises(ElkError):
            Client(transport="udp", tls=True)

    def test_byte_timeout(self):
        listener = socket.socket()
        listener.bind(("127.0.0.1", 0))
        listener.listen(2)
        self.addCleanup(listener.close)

        def serve(stall):
            conn, _ = listener.accept()
            with conn:
                head = conn.recv(12)
                reply = struct.pack(">HHHBBBH", struct.unpack(">H", head[:2])[0], 0, 5, head[6], 3, 2, 42)
                conn.sendall(reply[:8])
                time.sleep(stall)
                try:
                    conn.sendall(reply[8:])
                    conn.recv(1)
                except OSError:
                    pass

        port = listener.getsockname()[1]
        t = threading.Thread(target=serve, args=(0.6,))
        t.start()
        with Client(port=port, timeout_ms=3000, byte_timeout_ms=100) as c:
            started = time.monotonic()
            with self.assertRaisesRegex(ElkError, "stalled") as cm:
                c.read_holding_registers(0, 1)
            self.assertEqual(cm.exception.status, Status.TIMEOUT)
            self.assertLess(time.monotonic() - started, 0.5)
        t.join()
        t = threading.Thread(target=serve, args=(0.2,))
        t.start()
        with Client(port=port, timeout_ms=3000) as c:
            self.assertEqual(c.read_holding_registers(0, 1), [42])
        t.join()

    def test_tls(self):
        try:
            Client(tls=True, tls_ca_file="tests/tls/ca.pem")
        except ElkError as e:
            if e.status == Status.UNSUPPORTED:
                self.skipTest("the library is built without TLS")
            raise
        ctx = elk.Context()
        self.addCleanup(ctx.close)
        dev = ctx.add_device(1)
        dev.add_point("holding", 0, "u16", 77)
        dev.add_endpoint("ep")
        endpoint = ctx.serve(port=0, id="ep", tls_enabled=True, tls_certificate="tests/tls/server.pem",
                           tls_private_key="tests/tls/server.key", tls_ca_certificate="tests/tls/ca.pem",
                           tls_require_client_certificate=True).start()
        self.addCleanup(endpoint.close)
        port = endpoint.port
        with Client(port=port, tls=True, tls_ca_file="tests/tls/ca.pem", tls_cert_file="tests/tls/client.pem",
                    tls_key_file="tests/tls/client.key") as c:
            self.assertEqual(c.read_holding_registers(0, 1), [77])
        with Client(port=port, tls=True, tls_ca_file="tests/tls/ca.pem", tls_cert_file="tests/tls/client.pem",
                    tls_key_file="tests/tls/client.key", tls_server_name="wrong.example") as c:
            with self.assertRaisesRegex(ElkError, "hostname mismatch"):
                c.read_holding_registers(0, 1)
        with Client(port=port, tls=True, tls_ca_file="tests/tls/ca.pem") as c:
            with self.assertRaises(ElkError) as cm:
                c.read_holding_registers(0, 1)
            self.assertEqual(cm.exception.status, Status.IO)

    def test_exception_timeout_and_arguments(self):
        port = self.serve()
        with Client(port=port, timeout_ms=150, retries=1) as c:
            with self.assertRaises(ModbusException) as cm:
                c.read_holding_registers(5000, 1)
            self.assertEqual(cm.exception.code, 2)
            self.assertEqual(cm.exception.status, Status.EXCEPTION)
            self.assertIsInstance(cm.exception, ElkError)
            with self.assertRaises(ModbusException) as cm:
                c.read_holding_registers(0, 1, unit=9)
            self.assertEqual(cm.exception.code, 11)
            with self.assertRaises(ModbusException) as cm:
                c.request(0x43)
            self.assertEqual(cm.exception.code, 5)
            with self.assertRaises(ElkError) as cm:
                c.request(0x42)
            self.assertEqual(cm.exception.status, Status.TIMEOUT)
            self.assertEqual(c.read_holding_registers(1, 1), [101])  # reconnected after the timeout
            with self.assertRaises(ElkError):
                c.read_holding_registers(0, 0)
            with self.assertRaises(ElkError):
                c.read_holding_registers(70000, 1)
            with self.assertRaises(ElkError):
                c.write_register(0, 70000)

    def test_rs485(self):
        self.assertEqual(elk.Rs485.KERNEL, 1)
        with self.assertRaises(ElkError) as cm:
            Client(rs485=elk.Rs485Options("kernel"))  # tcp is not a serial mode
        self.assertEqual(cm.exception.status, Status.INVALID)
        with self.assertRaises(ElkError):
            Client(transport="rtu-device", path="/dev/ttyUSB0",
                   rs485=elk.Rs485Options("kernel", rts_delay_after_us=100001))
        with self.assertRaises(ElkError):
            Client(transport="rtu-device", path="/dev/ttyUSB0", rs485=elk.Rs485Options("manual"))
        Client(transport="rtu-device", path="/dev/ttyUSB0", rs485=elk.Rs485Options("off", rts_active_low=True)).close()

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a PTY")
    def test_rs485_refused_by_a_pty(self):
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        path = os.ttyname(slave)
        # A PTY has no RS-485 driver: the first call fails with the serial error class.
        with Client(transport="ascii-device", path=path, baud=19200, timeout_ms=200,
                    rs485=elk.Rs485Options(elk.Rs485.KERNEL, rts_delay_before_us=1500)) as c:
            with self.assertRaisesRegex(ElkError, "RS-485") as cm:
                c.connect()
            self.assertEqual(cm.exception.status, Status.IO)

    def test_rs485_rts_client(self):
        calls = []
        with self.assertRaises(ElkError):  # a callback only goes with the rts mode
            Client(transport="rtu-device", path="/dev/ttyUSB0",
                   rs485=elk.Rs485Options("kernel", set_rts=calls.append))
        with self.assertRaises(ElkError):
            Client(rs485=elk.Rs485Options("rts"))  # tcp is not a serial mode
        Client(transport="rtu-device", path="/dev/ttyUSB0",
               rs485=elk.Rs485Options("rts", rts_delay_before_us=500, set_rts=calls.append)).close()
        self.assertEqual(calls, [])  # nothing is opened before the first call

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a PTY")
    def test_rs485_rts_callback_brackets_a_request(self):
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        events = []
        received = bytearray()

        def peer():
            deadline = time.monotonic() + 3
            while len(received) < 8 and time.monotonic() < deadline:
                try:
                    received.extend(os.read(master, 64))
                except BlockingIOError:
                    time.sleep(0.0005)

        import fcntl
        fcntl.fcntl(master, fcntl.F_SETFL, fcntl.fcntl(master, fcntl.F_GETFL) | os.O_NONBLOCK)
        thread = threading.Thread(target=peer)
        with Client(transport="rtu-device", path=os.ttyname(slave), baud=19200, timeout_ms=150,
                    rs485=elk.Rs485Options("rts", rts_delay_before_us=3000, rts_delay_after_us=2000,
                                              set_rts=lambda t: events.append((t, time.monotonic())))) as c:
            c.connect()
            self.assertEqual([e[0] for e in events], [False])
            thread.start()
            with self.assertRaises(ElkError) as cm:  # nobody answers
                c.read_holding_registers(0, 1)
            thread.join()
            self.assertEqual(cm.exception.status, Status.TIMEOUT)
        self.assertEqual([e[0] for e in events], [False, True, False])
        self.assertEqual(len(received), 8)
        air = 8 * 10 / 19200
        self.assertGreaterEqual(events[2][1] - events[1][1], 0.005 + air - 0.0005)

    def test_open_errors_and_closed_client(self):
        with self.assertRaisesRegex(ElkError, "not an ip"):
            Client(address="not an ip")
        with self.assertRaises(ElkError):
            Client(transport="rtu-pty")
        c = Client(port=free_port())
        with self.assertRaises(ElkError) as cm:
            c.connect()
        self.assertEqual(cm.exception.status, Status.IO)
        c.close()
        c.close()
        with self.assertRaisesRegex(ElkError, "closed"):
            c.read_coils(0, 1)

    def test_default_unit(self):
        port = self.serve()
        with Client(port=port, unit=9) as c:
            with self.assertRaises(ModbusException):
                c.read_holding_registers(0, 1)
            self.assertEqual(c.read_holding_registers(0, 1, unit=1), [100])



    def test_mqtt_subscriptions_feed_a_mailbox(self):
        broker = StubBroker({"plant/a/temp": "21.5", "plant/flag": "true"})
        self.addCleanup(broker.close)
        with elk.Mailbox() as mailbox, Client(transport="mqtt", port=broker.port, timeout_ms=2000) as c:
            c.subscribe("plant/a/#", mailbox, "f32")
            c.subscribe("plant/flag", mailbox, "bool")
            first = mailbox.receive(0)  # the retained messages are there at once
            self.assertEqual((first.topic, first.value), ("plant/a/temp", 21.5))
            self.assertIs(mailbox.receive(0).value, True)
            with self.assertRaises(ElkError) as raised:
                mailbox.receive(50)
            self.assertEqual(raised.exception.status, Status.TIMEOUT)
            broker.push("plant/a/other", "-2.5")
            broker.push("plant/flag", "false")
            self.assertEqual(mailbox.receive(2000).value, -2.5)
            self.assertIs(mailbox.receive(2000).value, False)
            self.assertEqual(mailbox.dropped, 0)
            c.unsubscribe("plant/flag", mailbox)
            with self.assertRaises(ElkError):
                c.unsubscribe("plant/flag", mailbox)
        with self.assertRaises(ElkError):
            mailbox.receive(0)  # closed

    def test_modbus_client_has_no_subscriptions(self):
        with elk.Mailbox() as mailbox, Client(port=self.serve()) as c:
            with self.assertRaises(ElkError) as raised:
                c.subscribe("plant/a", mailbox)
            self.assertEqual(raised.exception.status, Status.INVALID)


if __name__ == "__main__":
    unittest.main()
