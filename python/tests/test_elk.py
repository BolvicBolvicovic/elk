import contextlib
import ctypes
import dataclasses
import io
import json
import os
import re
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

import elk
from pairs import pair
from elk import ElkError, EndpointOptions

CONFIG = """
(endpoint "ep-1" (port {port}))
(device "cfg" (id (modbus 7))
  (point "p0" (id (modbus (holding 0))) (static 42) (access read-only))
  (point "p1" (id (modbus (holding 1))) (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap)) (access read-only)))
"""


DEVICES = CONFIG.split("\n", 2)[2]  # the config without its (endpoint ...) line

# The devices alone, plus an endpoint that serves them: a config without an (endpoint ...) form
# has none, and the serve helper needs an endpoint name.
SERVED_DEVICES = '(endpoint "ep" (port 15020))\n' + DEVICES


def free_port(kind=socket.SOCK_STREAM):
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def mbap_read(sock, unit, address, count=1, fc=3):
    """Sends an MBAP read request and returns the register values (or the exception code)."""
    sock.sendall(struct.pack(">HHHBBHH", 1, 0, 6, unit, fc, address, count))
    reply = b""
    while len(reply) < 9:
        chunk = sock.recv(256)
        if not chunk:
            raise EOFError("connection closed")
        reply += chunk
    length = struct.unpack(">H", reply[4:6])[0]
    while len(reply) < 6 + length:
        reply += sock.recv(256)
    if reply[7] & 0x80:
        return ("exception", reply[8])
    return list(struct.unpack(">%dH" % (reply[8] // 2), reply[9:9 + reply[8]]))


class VersionTest(unittest.TestCase):
    def test_version(self):
        self.assertEqual(elk.library_version(), elk.__version__)

    def test_version_matches_header(self):
        header = Path(__file__).resolve().parents[2] / "include" / "elk.h"
        if not header.exists():
            self.skipTest("not in a checkout")
        text = header.read_text()
        parts = [next(l.split()[-1] for l in text.splitlines()
                      if l.startswith("#define ELK_VERSION_" + n)) for n in
                 ("MAJOR", "MINOR", "PATCH")]
        self.assertEqual(".".join(parts), elk.__version__)

    def test_defaults_convert_to_the_c_defaults(self):
        c, _keep = EndpointOptions()._to_c()
        self.assertEqual((c.link.tcp.port, c.link.tcp.any_port, c.http_any_port, c.link.tcp.tls.optional_client_certificate),
                         (1502, False, False, False))
        c, _keep = EndpointOptions(port=0, http_port=0, tls_require_client_certificate=False)._to_c()
        self.assertEqual((c.link.tcp.port, c.link.tcp.any_port, c.http_any_port, c.link.tcp.tls.optional_client_certificate),
                         (0, True, True, True))

    def test_enums_match_c(self):
        from elk import _lib
        text = (Path(__file__).resolve().parents[2] / "include" / "elk.h").read_text()
        results = re.findall(r"^\tX\((ELK_\w+)\)", text.split("#define ELK_RESULTS(X)")[1].split("\n\n")[0], re.M)
        self.assertEqual([r for r in results], [("ELK_" if s in (elk.Status.OK, elk.Status.STOPPED) else "ELK_ERR_") + s.name for s in elk.Status])
        links = re.findall(r'^\tX\(ELK_LINK_\w+, "([\w-]+)"\)', text.split("#define ELK_LINKS(X)")[1].split("\n\n")[0], re.M)
        self.assertEqual(links, [m.name.lower() for m in elk.Link])
        framings = re.findall(r'^\tX\(ELK_FRAMING_\w+, "([\w-]+)"\)', text.split("#define ELK_FRAMINGS(X)")[1].split("\n\n")[0], re.M)
        self.assertEqual(framings, [m.name.lower() for m in elk.Framing])


def header_fields(text, tag):
    """Field names of `struct TAG { ... };` in elk.h; nested anonymous structs and unions
    give "outer.inner" names next to "outer"."""
    body = re.search(r"\n(?:struct|union) %s\s*\{(.*?)\n\};" % tag, text, re.S).group(1)
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    stack = [[]]
    for line in body.split("\n"):
        line = line.strip()
        if not line or line in ("struct", "union"):
            continue
        one = re.match(r"struct \{(.*?)\}\s*(\w+);$", line)
        if one:		# a one-line struct member: `struct { T min, max; } as_u16;`
            inner = [part.split()[-1] for part in one.group(1).rstrip("; ").split(",")]
            stack[-1].append(one.group(2))
            stack[-1].extend(f"{one.group(2)}.{n}" for n in inner)
            continue
        if line == "{":
            stack.append([])
        elif line.startswith("}"):
            named = re.match(r"\}\s*(\w+)", line)
            inner = stack.pop()
            if named is None:		# an anonymous struct or union: its members belong to the outer one
                stack[-1].extend(inner)
                continue
            name = named.group(1)
            stack[-1].append(name)
            stack[-1].extend(f"{name}.{n}" for n in inner)
        else:
            for part in line.rstrip(";").split(","):
                part = re.sub(r"\[.*?\]", "", part).strip()
                stack[-1].append(part.split()[-1].lstrip("*"))
    assert len(stack) == 1
    return set(stack[0])


class LayoutTest(unittest.TestCase):
    """The ctypes structs must match the C structs field by field (see python/tests/layout.c)."""

    def test_layout(self):
        path = os.environ.get("ELK_LAYOUT")
        if not path:
            self.skipTest("ELK_LAYOUT not set; run `make python-tests`")
        from elk import _lib
        c = {}
        for line in Path(path).read_text().split("\n"):
            if line:
                name, *nums = line.split()
                c[name] = tuple(int(n) for n in nums)

        def mine(prefix, cls, nested):
            """Top-level fields plus the given (path, member, struct) nested ones."""
            out = {prefix: (ctypes.sizeof(cls),)}
            for name, _ in cls._fields_:
                d = getattr(cls, name)
                out[f"{prefix}.{name.rstrip('_')}"] = (d.offset, d.size)
            for base, inner in nested:
                off = getattr(cls, base.split("[")[0]).offset
                for name, _ in inner._fields_:
                    d = getattr(inner, name)
                    out[f"{prefix}.{base}.{name.rstrip('_')}"] = (off + d.offset, d.size)
            return out

        expected = {}
        expected.update(mine("O", _lib.EndpointOptionsC, []))
        expected.update(mine("TL", _lib.TlsOptionsC, []))
        expected.update(mine("LK", _lib.LinkOptionsC, []))
        del expected["LK.u"]
        for name in ("tcp", "udp", "serial", "fd"):	# members of the anonymous union of elk_link_options_t
            d = getattr(_lib.LinkOptionsC, name)
            expected[f"LK.{name}"] = (d.offset, d.size)
        expected.update(mine("TCP", _lib.TcpOptionsC, []))
        expected.update(mine("UDP", _lib.UdpOptionsC, []))
        expected.update(mine("SER", _lib.SerialOptionsC, []))
        expected.update(mine("FDO", _lib.FdOptionsC, []))
        expected.update(mine("MQ", _lib.MqttOptionsC, []))
        expected.update(mine("P", _lib.PointC, [("ramp", _lib._Ramp), ("sine", _lib._Sine),
                                                ("lag", _lib._Lag), ("noise", _lib._Noise),
                                                ("degradation", _lib._Degradation), ("clock", _lib._PointClock),
                                                ("value", _lib._PointValue), ("range", _lib._PointRange)]))
        del expected["P._u"], expected["P._p"]
        for name in ("value", "range", "ramp", "sine", "lag", "clock"):	# members of the anonymous unions of elk_point_t
            d = getattr(_lib.PointC, name)
            expected[f"P.{name}"] = (d.offset, d.size)
        expected.update(mine("PI", _lib.PointInfoC, []))
        expected.update(mine("ID", _lib.IdC, []))
        expected.update(mine("I", _lib.DeviceInfoC, [("functions[0]", _lib._InfoFunction)]))
        expected.update(mine("FO", _lib.FaultOwnerC, []))
        expected.update(mine("HK", _lib.HookC, []))
        expected.update(mine("A", _lib.AccessC, [("payload", _lib._AccessPayloadC)]))
        for member, icls in (("table", _lib._AccessTableC), ("file_record", _lib._AccessFileRecordC),
                             ("fifo", _lib._AccessFifoC), ("canopen", _lib._AccessCanopenC)):
            base = _lib.AccessC.payload.offset + getattr(_lib._AccessPayloadC, member).offset
            for name, _ in icls._fields_:
                d = getattr(icls, name)
                expected[f"A.payload.{member}.{name}"] = (base + d.offset, d.size)
        expected.update(mine("FR", _lib.FrameC, []))
        expected.update(mine("AI", _lib.ActionInfoC, [("params[0]", _lib._ActionParam)]))
        expected.update(mine("AP", _lib.ActionParamC, []))
        expected.update(mine("CN", _lib.ConnectionC, []))
        expected.update(mine("CO", _lib.ClientOptionsC, []))
        expected.update(mine("RS", _lib.Rs485OptionsC, []))
        expected.update(mine("MEO", _lib.ModbusEndpointOptionsC, []))
        expected.update(mine("MGW", _lib.ModbusGatewayC, []))
        expected.update(mine("MDI", _lib.ModbusDeviceInfoC, []))
        expected.update(mine("MDO", _lib.ModbusDeviceOptionsC, []))
        expected.update(mine("PF", _lib.PollFdC, []))
        expected.update(mine("CF", _lib.ClientFileRecordC, []))
        expected.update(mine("RQ", _lib.RequestC, [("payload", _lib._ModbusPayloadC)]))
        for member, icls in _lib._ModbusPayloadC._fields_:
            base = _lib.RequestC.payload.offset + getattr(_lib._ModbusPayloadC, member).offset
            for name, _ in icls._fields_:
                d = getattr(icls, name)
                expected[f"RQ.payload.{member}.{name}"] = (base + d.offset, d.size)
        expected.update(mine("FL", _lib.FaultC, [("schedule[0]", _lib._FaultStep)]))
        expected.update(mine("VL", _lib.ValueC, []))
        del expected["VL._u"]
        for name in ("value", "text", "text_capacity"):	# members of the anonymous union of elk_value_t
            d = getattr(_lib.ValueC, name)
            expected[f"VL.{name}"] = (d.offset, d.size)
        for name, _ in _lib._PointValue._fields_:
            d = getattr(_lib._PointValue, name)
            expected[f"VL.value.{name}"] = (_lib.ValueC.value.offset + d.offset, d.size)
        expected.update(mine("TG", _lib.TargetC, []))
        expected.update(mine("MG", _lib.MessageC, []))
        expected.update(mine("LS", _lib.ListC, []))
        expected.update(mine("RO2", _lib.RestartOptionsC, []))
        expected.update(mine("SC", _lib.StateChangeC, []))
        expected.update(mine("HE", _lib.HealthC, []))
        expected.update(mine("RI", _lib.RemoteInfoC, []))
        expected.update(mine("CU", _lib.CustomFaultC, [("schedule[0]", _lib._FaultStep), ("modbus", _lib._CustomFaultModbusC)]))
        expected.update(mine("DO", _lib.DeviceOptionsC, []))
        expected.update(mine("PA", _lib.PointActionC, []))
        expected.update(mine("RO", _lib.RemoteOptionsC, []))
        expected.update(mine("OP", _lib.OptionsC, []))
        expected.update(mine("FC", _lib.FunctionC, []))
        expected.update(mine("FID", _lib.FunctionIdsC, []))
        expected.update(mine("CL", _lib.CallC, [("payload", _lib._CallPayloadC)]))
        base = _lib.CallC.payload.offset + _lib._CallPayloadC.modbus.offset
        for name, _ in _lib._ModbusCallC._fields_:
            d = getattr(_lib._ModbusCallC, name)
            expected[f"CL.payload.modbus.{name}"] = (base + d.offset, d.size)
        expected.update(mine("RP", _lib.ReplyC, []))
        expected.update(mine("IO", _lib.IdObjectC, []))
        expected.update(mine("REC", _lib.FileRecordC, []))
        expected.update(mine("FI", _lib.FifoC, []))
        expected.update(mine("CAN", _lib.CanopenObjectC, []))
        for key in ("faults_count", "space_count", "protocols", "fault_steps", "custom_fault_max"):
            self.assertIn(key, c)
        self.assertEqual(c.pop("custom_fault_max"), (4, 32, 8))
        self.assertEqual(c.pop("faults_count"), (9,))
        self.assertEqual(c.pop("space_count"), (4,))
        self.assertEqual(c.pop("protocols"), (_lib.PROTOCOL_NONE, _lib.PROTOCOL_MODBUS, _lib.PROTOCOL_MQTT,
                                              _lib.PROTOCOL_COUNT))
        self.assertEqual(c.pop("fault_steps"), (8,))
        self.assertEqual(c, expected)

        # The field lists come from the header itself, so a field added to a C struct without
        # a matching ctypes field or layout.c entry fails here.
        header = Path(__file__).resolve().parents[2] / "include" / "elk.h"
        if not header.exists():
            self.skipTest("include/elk.h not found")
        text = "\n".join(h.read_text() for h in sorted(header.parent.rglob("*.h")))
        nested = {"P": {"ramp": _lib._Ramp, "sine": _lib._Sine, "lag": _lib._Lag, "noise": _lib._Noise,
                        "degradation": _lib._Degradation, "clock": _lib._PointClock, "value": _lib._PointValue,
                        "range": _lib._PointRange},
                  "FL": {"schedule": _lib._FaultStep},
                  "CU": {"schedule": _lib._FaultStep, "modbus": _lib._CustomFaultModbusC},
                  "I": {"functions": _lib._InfoFunction},
                  "AI": {"params": _lib._ActionParam},
                  "VL": {"value": _lib._PointValue}}
        for key, tag, cls in (("O", "elk_endpoint_t", _lib.EndpointOptionsC),
                              ("TL", "elk_tls_options_t", _lib.TlsOptionsC),
                              ("LK", "elk_link_options_t", _lib.LinkOptionsC),
                              ("TCP", "elk_tcp_options_t", _lib.TcpOptionsC),
                              ("UDP", "elk_udp_options_t", _lib.UdpOptionsC),
                              ("SER", "elk_serial_options_t", _lib.SerialOptionsC),
                              ("FDO", "elk_fd_options_t", _lib.FdOptionsC),
                              ("MQ", "elk_mqtt_options_t", _lib.MqttOptionsC),
                              ("P", "elk_point_t", _lib.PointC),
                              ("PI", "elk_point_info_t", _lib.PointInfoC),
                              ("ID", "elk_id_t", _lib.IdC),
                              ("I", "elk_device_info_t", _lib.DeviceInfoC),
                              ("A", "elk_access_t", _lib.AccessC),
                              ("FR", "elk_frame_t", _lib.FrameC),
                              ("AI", "elk_action_info_t", _lib.ActionInfoC),
                              ("AP", "elk_action_param_t", _lib.ActionParamC),
                              ("CN", "elk_connection_t", _lib.ConnectionC),
                              ("CO", "elk_client_options_t", _lib.ClientOptionsC),
                              ("RS", "elk_rs485_options_t", _lib.Rs485OptionsC),
                              ("PF", "elk_poll_fd_t", _lib.PollFdC),
                              ("CF", "elk_modbus_client_file_record_t", _lib.ClientFileRecordC),
                              ("RQ", "elk_modbus_request_t", _lib.RequestC),
                              ("FL", "elk_fault_t", _lib.FaultC),
                              ("VL", "elk_value_t", _lib.ValueC),
                              ("TG", "elk_target_t", _lib.TargetC),
                              ("MG", "elk_message_t", _lib.MessageC),
                              ("FO", "elk_fault_owner_t", _lib.FaultOwnerC),
                              ("HK", "elk_hook_t", _lib.HookC),
                              ("LS", "elk_list_t", _lib.ListC),
                              ("RO2", "elk_restart_options_t", _lib.RestartOptionsC),
                              ("SC", "elk_state_change_t", _lib.StateChangeC),
                              ("HE", "elk_health_t", _lib.HealthC),
                              ("RI", "elk_remote_info_t", _lib.RemoteInfoC),
                              ("CU", "elk_custom_fault_t", _lib.CustomFaultC),
                              ("DO", "elk_device_t", _lib.DeviceOptionsC),
                              ("MGW", "elk_modbus_gateway_t", _lib.ModbusGatewayC),
                              ("MDI", "elk_modbus_device_info_t", _lib.ModbusDeviceInfoC),
                              ("MDO", "elk_modbus_device_options_t", _lib.ModbusDeviceOptionsC),
                              ("MEO", "elk_modbus_endpoint_options_t", _lib.ModbusEndpointOptionsC),
                              ("RO", "elk_remote_t", _lib.RemoteOptionsC),
                              ("OP", "elk_options_t", _lib.OptionsC),
                              ("FC", "elk_function_t", _lib.FunctionC),
                              ("FID", "elk_function_ids_t", _lib.FunctionIdsC),
                              ("CL", "elk_call_t", _lib.CallC),
                              ("RP", "elk_reply_t", _lib.ReplyC),
                              ("IO", "elk_modbus_id_object_t", _lib.IdObjectC),
                              ("REC", "elk_modbus_file_record_t", _lib.FileRecordC),
                              ("FI", "elk_modbus_fifo_t", _lib.FifoC),
                              ("CAN", "elk_modbus_canopen_object_t", _lib.CanopenObjectC)):
            want = header_fields(text, tag)
            have = set()
            for name, _ in cls._fields_:
                if key == "VL" and name == "_u":	# the anonymous union of elk_value_t
                    have.update(["value", "text", "text_capacity"])
                    continue
                if key == "LK" and name == "u":	# the anonymous union of elk_link_options_t
                    have.update(["tcp", "udp", "serial", "fd"])
                    continue
                if key == "P" and name == "_u":	# the anonymous union of elk_point_t
                    have.update(["value", "range"])
                    continue
                if key == "P" and name == "_p":
                    for inner in ("ramp", "sine", "lag", "clock"):
                        have.add(inner)
                        have.update(f"{inner}.{n.rstrip('_')}" for n, _ in nested["P"][inner]._fields_)
                    continue
                have.add(name.rstrip("_"))
                for inner, icls in nested.get(key, {}).items():
                    if name == inner:
                        have.update(f"{inner}.{n.rstrip('_')}" for n, _ in icls._fields_)
                if key == "A" and name == "payload":
                    for member, icls in (("table", _lib._AccessTableC), ("file_record", _lib._AccessFileRecordC),
                                         ("fifo", _lib._AccessFifoC), ("canopen", _lib._AccessCanopenC)):
                        have.update([f"payload.{member}"] + [f"payload.{member}.{n}" for n, _ in icls._fields_])
                if key == "RQ" and name == "payload":
                    for member, icls in _lib._ModbusPayloadC._fields_:
                        have.update([f"payload.{member}"] + [f"payload.{member}.{n}" for n, _ in icls._fields_])
                if key == "CL" and name == "payload":
                    have.update(["payload.modbus"] + [f"payload.modbus.{n}" for n, _ in _lib._ModbusCallC._fields_])
            laid_out = {re.sub(r"\[\d+\]", "", k[len(key) + 1:]) for k in c if k.startswith(key + ".")}
            # `value` and `range` are named unions (elk_scalar_t, elk_range_t): checked on their own below.
            for union in ("value", "range"):
                if key in ("P", "VL"):
                    have = {n for n in have if not n.startswith(union + ".")}
                    laid_out = {n for n in laid_out if not n.startswith(union + ".")}
            self.assertEqual(want, have, f"{tag}: header and ctypes fields differ")
            self.assertEqual(want, laid_out, f"{tag}: header and layout.c fields differ")
        for tag, cls, prefixes in (("elk_scalar_t", _lib._PointValue, ("P.value.", "VL.value.")),
                                   ("elk_range_t", _lib._PointRange, ("P.range.",))):
            want = {n for n in header_fields(text, tag) if "." not in n}	# the limits of a range are checked in layout.c
            self.assertEqual(want, {n for n, _ in cls._fields_}, f"{tag}: header and ctypes fields differ")
            for prefix in prefixes:
                laid_out = {k[len(prefix):] for k in c if k.startswith(prefix) and k.count(".") == prefix.count(".")}
                self.assertEqual(want, laid_out, f"{tag}: header and layout.c fields differ ({prefix})")


class DeviceTest(unittest.TestCase):
    def setUp(self):
        self.ctx = elk.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1, "unit-one")

    def test_devices(self):
        self.assertIs(self.ctx.find_device(1), self.dev)
        self.assertIsNone(self.ctx.find_device(2))
        self.ctx.add_device(2)
        self.assertEqual([d.unit_id for d in self.ctx.devices], [1, 2])
        self.assertEqual([d.unit_id for d in self.ctx], [1, 2])
        self.assertEqual(self.dev.name, "unit-one")
        with self.assertRaises(ElkError):
            self.ctx.add_device(3, "x" * 64)
        with self.assertRaisesRegex(ElkError, "already used"):
            self.ctx.add_device(3, "unit-one")

    def test_remove_device(self):
        other = self.ctx.add_device(2)
        self.ctx.remove_device(self.dev)
        self.assertEqual([d.unit_id for d in self.ctx.devices], [2])
        self.assertIsNone(self.ctx.find_device(1))
        self.assertIs(self.ctx.find_device(2), other)
        with self.assertRaisesRegex(ElkError, "removed"):
            self.dev.unit_id
        with self.assertRaisesRegex(ElkError, "removed"):
            self.ctx.remove_device(self.dev)
        self.assertEqual(repr(self.dev), "<Device removed>")
        # The unit id and the name are free again.
        again = self.ctx.add_device(1, "unit-one")
        self.assertIsNot(again, self.dev)
        self.assertEqual(len(self.ctx), 2)
        with self.assertRaisesRegex(ElkError, "must be a Device"):
            self.ctx.remove_device(object())
        with elk.Context() as foreign:
            with self.assertRaisesRegex(ElkError, "this context"):
                foreign.remove_device(again)

    def test_remove_device_is_refused_while_an_endpoint_serves_it(self):
        self.dev.add_endpoint("ep")
        endpoint = self.ctx.serve(EndpointOptions(port=0, name="ep"))
        with self.assertRaisesRegex(ElkError, "open endpoint"):
            self.ctx.remove_device(self.dev)
        endpoint.close()
        self.ctx.remove_device(self.dev)
        self.assertEqual(len(self.ctx), 0)

    def test_bindings_are_listed_and_dropped(self):
        other = self.ctx.add_device(2, "other")
        self.dev.add_endpoint("ep")
        self.dev.add_endpoint("spare")
        other.add_endpoint("ep")
        self.assertEqual(self.dev.endpoints, ["ep", "spare"])
        endpoint = self.ctx.serve(EndpointOptions(port=0, name="ep"))
        self.assertEqual(endpoint.devices, [self.dev, other])
        with self.assertRaisesRegex(ElkError, "serves device"):
            self.dev.remove_endpoint("ep")
        self.dev.remove_endpoint("spare")
        self.assertEqual(self.dev.endpoints, ["ep"])
        with self.assertRaisesRegex(ElkError, "not assigned"):
            self.dev.remove_endpoint("spare")
        endpoint.close()
        self.dev.remove_endpoint("ep")
        self.assertEqual(self.dev.endpoints, [])
        again = self.ctx.serve(EndpointOptions(port=0, name="ep"))
        self.assertEqual(again.devices, [other])

    def test_static_64_bit_start_values_are_exact(self):
        cases = [("u64", 2 ** 64 - 1), ("s64", -(2 ** 63) + 1), ("u64", 2 ** 53 + 1)]
        for i, (type_, value) in enumerate(cases):
            self.dev.add_point("holding", 4 * i, type_, value)
            self.assertEqual(self.dev.read("holding", 4 * i, 4), elk.value_to_registers(value, type_))

    def test_shared_unit_id_conflicts_only_on_one_endpoint(self):
        twin = self.ctx.add_device(1, "twin")  # a shared unit id is not an error by itself
        self.dev.add_endpoint("a")
        twin.add_endpoint("b")
        with self.assertRaisesRegex(ElkError, "unit id 1 .* already used .* endpoint 'a'"):
            twin.add_endpoint("a")

    def test_device_without_unit_id_simulates_but_no_endpoint_serves_it(self):
        pump = self.ctx.add_device(None, "pump")
        self.assertIsNone(pump.info().unit_id)
        self.assertIsNone(pump.unit_id)
        self.assertIsNone(self.ctx.find_device(0))
        with self.assertRaisesRegex(ElkError, "no unit id"):
            pump.add_endpoint("ep")
        with elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(name="plant", ids=None)])) as built:
            self.assertIsNone(built.devices[0].info().unit_id)

    def test_any_unit(self):
        other = self.ctx.add_device(2)
        separate = self.ctx.add_device(3, "separate")
        self.dev.add_endpoint("ep")
        other.add_endpoint("ep")
        separate.add_endpoint("other-ep")
        separate.set_any_unit()  # devices of separate endpoints may each have it
        self.assertFalse(self.dev.info().any_unit)
        self.dev.set_any_unit()
        self.assertTrue(self.dev.info().any_unit)
        with self.assertRaises(ElkError):
            other.set_any_unit(True)
        self.dev.set_any_unit(False)
        other.set_any_unit(True)
        self.assertTrue(other.info().any_unit)
        self.assertFalse(self.dev.info().any_unit)

    def test_points_and_read_write(self):
        d = self.dev
        d.add_point("holding", 0, "u16", 1234)
        d.add_point(elk.Space.HOLDING, 1, "f32", 1.5)
        d.add_point("holding", 3, "u32", 0x12345678, word_order="low-first")
        d.add_point("coil", 0, "bool", 1)
        d.add_point("input", 0, "s16", -5)
        self.assertEqual(d.read("holding", 0, 1), [1234])
        self.assertEqual(d.read("holding", 1, 2), [0x3FC0, 0])
        self.assertEqual(d.read("holding", 3, 2), [0x5678, 0x1234])
        self.assertEqual(d.read("coil", 0, 1), [1])
        self.assertEqual(d.get_value("holding-1"), 1.5)
        self.assertEqual(d.get_value("input-0"), -5)
        d.write("holding", 0, [7])
        self.assertEqual(d.get_value("holding-0"), 7)
        d.write("input", 0, 0xFFFB)  # the host plays the physical side
        self.assertEqual(d.get_value("input-0"), -5)
        d.set_value("holding-1", 2.25)
        self.assertEqual(d.get_value("holding-1"), 2.25)
        self.assertEqual(d.read("holding", 0, 0), [])
        info = d.info()
        self.assertEqual(info.unit_id, 1)
        self.assertEqual(info.name, "unit-one")
        self.assertEqual(info.point_counts["holding"], 3)
        self.assertEqual(info.point_counts["coil"], 1)
        self.assertEqual(info.faults, {})
        self.assertEqual(info.functions, [])
        pts = d.points()
        self.assertEqual([(q.space, q.address, q.type) for q in pts],
                         [(elk.Space.HOLDING, 0, elk.ValueType.U16),
                          (elk.Space.HOLDING, 1, elk.ValueType.F32),
                          (elk.Space.HOLDING, 3, elk.ValueType.U32),
                          (elk.Space.COIL, 0, elk.ValueType.BOOL),
                          (elk.Space.INPUT, 0, elk.ValueType.S16)])
        self.assertEqual(pts[2].word_order, elk.WordOrder.LOW_FIRST)

    def test_named_points(self):
        d = self.dev
        d.add_point("temperature", type="f32", value=3.14, modbus=("holding", 0), mqtt="/temperature", note="deg C")
        d.add_point("setpoint", value=7, modbus={"space": "holding", "address": 2})
        d.add_point("flag", modbus=("coil", 4))
        d.add_point("scratch")
        d.set_mqtt_prefix("/boiler")
        pts = d.points()
        self.assertEqual([(p.name, p.space, p.address) for p in pts],
                         [("temperature", elk.Space.HOLDING, 0),
                          ("setpoint", elk.Space.HOLDING, 2),
                          ("flag", elk.Space.COIL, 4),
                          ("scratch", elk.Space.NONE, 0)])
        self.assertEqual(pts[0].access, elk.PointAccess.READ_WRITE)
        self.assertEqual(pts[0].mqtt_topic, "/temperature")
        self.assertEqual(pts[0].note, "deg C")
        self.assertEqual(pts[1].access, elk.PointAccess.READ_WRITE)  # a named point is read-write unless access says otherwise
        self.assertEqual(pts[2].type, elk.ValueType.BOOL)
        self.assertEqual(pts[3].access, elk.PointAccess.READ_WRITE)  # whatever the protocol
        self.assertIsNone(pts[3].mqtt_topic)
        self.assertEqual(d.read("holding", 0, 2), [0x4048, 0xF5C3])
        with self.assertRaises(ElkError):
            d.set_mqtt_prefix("/bad+")

        for kwargs, why in [
            (dict(name="Bad_Name"), "lowercase"),
            (dict(name="x" * 64), "63"),
            (dict(modbus="holding"), "modbus must be"),
            (dict(modbus={"address": 5}), "modbus takes the keys"),
            (dict(space="holding"), "needs an address"),
            (dict(address=5), "without a table"),
            (dict(mqtt=""), "non-empty"),
            (dict(name="published", mqtt="/a/+"), "without"),
            (dict(name="bit", modbus=("input", 0), access="read-only"), "can refuse client writes"),
            (dict(name="hidden-bit", modbus=("input", 0), access="private"), "can refuse client writes"),
            (dict(name="odd", access="sometimes"), "invalid access"),
        ]:
            with self.assertRaisesRegex(ElkError, why):
                d.add_point(**kwargs)

    def test_point_access_on_a_point_without_a_modbus_id(self):
        d = self.dev
        d.add_point("locked", value=1, mqtt="/locked", access="read-only")
        d.add_point("hidden", value=1, mqtt="/hidden", access=elk.PointAccess.WRITE_ONLY)
        d.add_point("secret", value=1, mqtt="/secret", access="private")
        d.add_point("plain", value=1, mqtt="/plain")
        locked, hidden, secret, plain = d.points()[-4:]
        self.assertEqual(
            [p.access for p in (locked, hidden, secret, plain)],
            [elk.PointAccess.READ_ONLY, elk.PointAccess.WRITE_ONLY, elk.PointAccess.PRIVATE, elk.PointAccess.READ_WRITE])

    def test_protocol_ids(self):
        other = self.ctx.add_device(elk.ProtocolIds.device(7, "/boiler"), "ids")
        self.assertEqual(other.info().unit_id, 7)
        other.add_point("temperature", type="f32", value=3.5,
                        ids=elk.ProtocolIds.point("holding", 0, "/temperature"))
        point = other.points()[0]
        self.assertEqual((point.space, point.address), (elk.Space.HOLDING, 0))
        self.assertEqual((point.name, point.mqtt_topic), ("temperature", "/temperature"))
        self.assertEqual(point.access, elk.PointAccess.READ_WRITE)
        other.add_point("scratch", ids=elk.ProtocolIds(elk.ModbusId(elk.Space.NONE, 0)))
        self.assertEqual(other.points()[1].space, elk.Space.NONE)
        with self.assertRaisesRegex(ElkError, "not both"):
            other.add_point("x", ids=elk.ProtocolIds.point("coil", 1), space="coil", address=1)
        with self.assertRaisesRegex(ElkError, "0 to 255"):
            elk.ProtocolIds.device(999)
        with self.assertRaisesRegex(ElkError, "prefix"):
            self.ctx.add_device(elk.ProtocolIds.device(3, "/bad+"), "bad")

    def test_ramp(self):
        self.dev.add_point("holding", 0, "u16",
                           ramp={"from": 10, "to": 20, "step": 5, "every_ms": 60000, "mode": "hold"})
        self.dev.add_point("holding", 1, "u16", ramp=elk.Ramp(1, 9, 2, 1000, "bounce"))
        self.assertEqual(self.dev.get_value("holding-0"), 10)
        self.assertEqual(self.dev.read("holding", 1, 1), [1])
        with self.assertRaises(ElkError):
            self.dev.add_point("holding", 2, "u16", ramp={"from": 0, "to": 1, "step": 0, "every_ms": 1})
        with self.assertRaisesRegex(ElkError, "invalid ramp"):
            self.dev.add_point("holding", 2, "u16", ramp={"bogus": 1})

    def test_clock(self):
        self.dev.add_point("holding", 0, "u16", clock="year", clock_utc=True)
        self.dev.add_point("holding", 1, "u32", clock="unix")
        self.assertGreaterEqual(self.dev.get_value("holding-0"), 2024)
        self.assertGreater(self.dev.get_value("holding-1"), 1_700_000_000)
        with self.assertRaisesRegex(ElkError, "32-bit"):
            self.dev.add_point("holding", 5, "u16", clock="unix")
        with self.assertRaises(ElkError):
            self.dev.add_point("holding", 6, "float32", clock="hour")

    def test_errors(self):
        d = self.dev
        d.add_point("holding", 0)
        with self.assertRaisesRegex(ElkError, "invalid space"):
            d.read("nowhere", 0, 1)
        with self.assertRaisesRegex(ElkError, "invalid type"):
            d.add_point("holding", 5, "f128")
        with self.assertRaises(ElkError):
            d.add_point("holding", 0)  # overlap: the C message comes through
        with self.assertRaisesRegex(ElkError, "undefined or out of range"):
            d.read("holding", 100, 1)
        with self.assertRaises(ElkError):
            d.write("holding", 100, [1])
        with self.assertRaises(ElkError):
            d.write("holding", 0, [70000])
        with self.assertRaisesRegex(ElkError, "no point named"):
            d.get_value("holding-100")
        with self.assertRaises(ElkError):
            d.set_value("holding-100", 1)
        with self.assertRaises(ElkError):
            d.read("holding", 70000, 1)

    def test_closed_context(self):
        self.ctx.close()
        self.ctx.close()
        with self.assertRaisesRegex(ElkError, "closed"):
            self.dev.read("holding", 0, 1)
        with self.assertRaisesRegex(ElkError, "closed"):
            self.ctx.add_device(3)


class DataTypeTest(unittest.TestCase):
    """64-bit types, byte order and strings, checked against Python's struct module."""

    def setUp(self):
        self.ctx = elk.Context()
        self.addCleanup(self.ctx.close)
        self.dev = self.ctx.add_device(1)

    @staticmethod
    def registers(raw, word_order, byte_order):
        """The registers for the big-endian bytes `raw` the way the point layouts define them."""
        words = [raw[i:i + 2] for i in range(0, len(raw), 2)]
        if word_order == "low-first":
            words.reverse()
        if byte_order == "little":
            words = [w[::-1] for w in words]
        return [struct.unpack(">H", w)[0] for w in words]

    def test_every_type_word_order_and_byte_order(self):
        cases = [("u16", ">H", 0xBEEF), ("s16", ">h", -1234), ("u32", ">I", 0xDEADBEEF),
                 ("s32", ">i", -123456789), ("f32", ">f", 1.5),
                 ("u64", ">Q", 0x0102030405060000), ("s64", ">q", -0x0102030405060000),
                 ("f64", ">d", -123.456), ("float64", ">d", 2.5)]
        address = 0
        for name, fmt, value in cases:
            for word_order in ("high-first", "low-first"):
                for byte_order in ("big", "little"):
                    # Only 16-bit types ignore the word order, so skip the duplicate.
                    width = struct.calcsize(fmt) // 2
                    self.dev.add_point("holding", address, name, value, word_order=word_order,
                                       byte_order=byte_order)
                    want = self.registers(struct.pack(fmt, value), word_order, byte_order)
                    with self.subTest(type=name, word_order=word_order, byte_order=byte_order):
                        self.assertEqual(self.dev.read("holding", address, width), want)
                        if name in ("u64", "s64"):
                            # Above 2^53 the decoded value is a double; compare as one.
                            self.assertEqual(self.dev.get_value(f"holding-{address}"), float(value))
                        else:
                            self.assertEqual(self.dev.get_value(f"holding-{address}"),
                                             struct.unpack(fmt, struct.pack(fmt, value))[0])
                    address += width

    def test_four_common_32_bit_layouts(self):
        # 1.5f = 3F C0 00 00
        for word_order, byte_order, want in (("high-first", "big", [0x3FC0, 0x0000]),   # ABCD
                                              ("low-first", "big", [0x0000, 0x3FC0]),    # CDAB
                                              ("high-first", "little", [0xC03F, 0x0000]),  # BADC
                                              ("low-first", "little", [0x0000, 0xC03F])):  # DCBA
            ctx = elk.Context()
            self.addCleanup(ctx.close)
            dev = ctx.add_device(1)
            dev.add_point("input", 0, "f32", 1.5, word_order=word_order, byte_order=byte_order)
            self.assertEqual(dev.read("input", 0, 2), want)

    def test_set_value_and_client_writes_use_the_layout(self):
        d = self.dev
        d.add_point("holding", 0, "f64", 0, word_order="low-first", byte_order="little")
        d.write("holding", 0, self.registers(struct.pack(">d", 99.5), "low-first", "little"))
        self.assertEqual(d.get_value("holding-0"), 99.5)
        d.set_value("holding-0", -7.25)  # claims the point for the host
        want = self.registers(struct.pack(">d", -7.25), "low-first", "little")
        self.assertEqual(d.read("holding", 0, 4), want)

    def test_set_value_as_client_encodes_and_does_not_claim(self):
        d = self.dev
        d.add_point("holding", 0, "f64", 0, word_order="low-first", byte_order="little")
        d.set_value("holding-0", -7.25, as_client=True)
        want = self.registers(struct.pack(">d", -7.25), "low-first", "little")
        self.assertEqual(d.read("holding", 0, 4), want)
        d.set_value("holding-0", 1.5, as_client=True)  # still writable: it was not claimed
        d.set_value("holding-0", 2.5)  # claimed by the host now
        with self.assertRaises(ElkError):
            d.set_value("holding-0", 3.5, as_client=True)

    def test_release_undoes_a_host_write(self):
        d = self.dev
        d.add_point("holding", 0, "u16", 5, name="level")
        self.assertFalse(d.points()[0].pinned)
        d.set_value("level", 9)
        self.assertTrue(d.points()[0].pinned)
        with self.assertRaises(ElkError):
            d.set_value("level", 3, as_client=True)
        d.release("level")
        self.assertFalse(d.points()[0].pinned)
        self.assertEqual(d.get_value("level"), 5)  # back at its initial value
        d.set_value("level", 3, as_client=True)  # writable again
        with self.assertRaises(ElkError):
            d.release("level")  # not held any more
        with self.assertRaises(ElkError):
            d.release("nope")

    def test_sixty_four_bit_ramp(self):
        self.dev.add_point("holding", 0, "u64", ramp={"from": 5, "to": 5, "step": 1,
                                                       "every_ms": 1000, "mode": "hold"})
        self.assertEqual(self.dev.read("holding", 0, 4), [0, 0, 0, 5])

    def test_strings(self):
        d = self.dev
        d.add_point("holding", 0, "string", length=3, text="ABCDE")
        d.add_point("input", 0, "string", length=2, text="AB", byte_order="little")
        d.add_point("holding", 10, "string", length=2)
        self.assertEqual(d.read("holding", 0, 3), [0x4142, 0x4344, 0x4500])
        self.assertEqual(d.read("input", 0, 2), [0x4241, 0x0000])
        self.assertEqual(d.get_value("holding-0"), "ABCDE")
        self.assertEqual(d.get_value("input-0"), "AB")
        self.assertEqual(d.get_value("holding-10"), "")
        # A client write of raw registers updates the text.
        d.write("holding", 0, list(struct.unpack(">3H", b"Hi\0\0\0\0")))
        self.assertEqual(d.get_value("holding-0"), "Hi")
        d.set_value("holding-0", "XYZ")
        self.assertEqual(d.read("holding", 0, 3), [0x5859, 0x5A00, 0])
        d.write("holding", 0, [0x5859, 0x5A00, 0x1234])  # clients may write anything
        with self.assertRaisesRegex(ElkError, "longer than its registers"):
            d.set_value("holding-0", "1234567")
        with self.assertRaises(ElkError):
            d.get_value("holding-5")
        with self.assertRaises(ElkError):
            d.set_value("holding-0", 1)

    def test_string_errors(self):
        d = self.dev
        with self.assertRaisesRegex(ElkError, "between 1 and 123"):
            d.add_point("holding", 0, "string")
        with self.assertRaisesRegex(ElkError, "between 1 and 123"):
            d.add_point("holding", 0, "string", length=124)
        with self.assertRaisesRegex(ElkError, "longer than its registers"):
            d.add_point("holding", 0, "string", length=1, text="abc")
        with self.assertRaisesRegex(ElkError, "only applies"):
            d.add_point("holding", 0, "u16", text="abc")
        with self.assertRaisesRegex(ElkError, "invalid byte_order"):
            d.add_point("holding", 0, "u16", byte_order="middle")
        d.add_point("holding", 0, "string", length=123, text="x" * 246)
        self.assertEqual(d.get_value("holding-0"), "x" * 246)


class ConfigTest(unittest.TestCase):
    def test_load_config_and_serve_endpoint(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "cfg.scm"
            path.write_text(CONFIG.format(port=port))
            config = elk.load_config(path)
            self.assertEqual(len(config.endpoints), 1)
            self.assertEqual(config.endpoints[0].options.port, port)
            self.assertEqual(config.device_names, ("cfg",))
            with elk.Context.build(config) as ctx:
                self.assertEqual(ctx.find_device(7).get_value("p0"), 42)
                with ctx.endpoints[0].start() as endpoint:
                    with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                        self.assertEqual(mbap_read(sock, 7, 0), [42])
                    self.assertTrue(elk.probe(config.endpoints[0].options, 7))
                    self.assertTrue(endpoint.closed is False)
                self.assertTrue(endpoint.closed)
            with self.assertRaises(ElkError):
                elk.load_config(Path(tmp) / "missing.scm")

    def test_a_loaded_config_takes_devices_built_in_code(self):
        config = elk.load_config_text(CONFIG.format(port=free_port()))
        config.devices = [elk.BuildDevice(name="extra", ids=8, points=[{"modbus": ("holding", 0), "value": 5}])]
        with elk.Context.build(dataclasses.replace(config, check_only=True)) as ctx:
            self.assertEqual([d.unit_id for d in ctx.devices], [7, 8])
            self.assertEqual(ctx.find_device(7).get_value("p0"), 42)
            self.assertEqual(ctx.find_device(8).get_value("holding-0"), 5)
            self.assertEqual(ctx.endpoints, [])

    def test_loaded_endpoint_faults(self):
        port = free_port()
        text = (f"(endpoint \"ep-2\" (port {port}) (fault (kind drop) (schedule (step (after-ms 0) (count 1))))"
                " (fault (kind delay) (delay-ms 5) (percent 30))"
                " (fault (kind restart) (delay-ms 250) (percent 0)))"
                " (device \"dev-3\" (id (modbus 7)) (endpoints \"ep-2\") (point \"p0\" (id (modbus (holding 0))) (static 42) (access read-only)))")
        config = elk.load_config_text(text)
        self.assertEqual(config.endpoints[0].faults,
                         {"delay": {"percent": 30, "delay_ms": 5},
                          "drop": {"schedule": [(0, 1)]},
                          "restart": {"percent": 0, "down_ms": 250}})
        del config.endpoints[0].faults["restart"]	# percent 0 means 100 for a fault set from Python
        with elk.Context.build(config) as ctx:
            with ctx.endpoints[0].start() as endpoint:
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    sock.sendall(struct.pack(">HHHBBHH", 1, 0, 6, 7, 3, 0, 1))
                    sock.settimeout(0.3)
                    with self.assertRaises(socket.timeout):
                        sock.recv(16)
                    sock.settimeout(2)
                    self.assertEqual(mbap_read(sock, 7, 0), [42])
                self.assertIn('elk_endpoint_faults_total{kind="drop"} 1', endpoint.metrics())
        with self.assertRaisesRegex(ElkError, "only one is allowed per kind"):
            elk.load_config_text("(endpoint \"ep-4\" (fault (kind drop)) (fault (kind drop)))"
                                 " (device \"dev-5\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (access read-only)))")

    def test_load_config_text(self):
        port = free_port()
        config = elk.load_config_text(CONFIG.format(port=port))
        self.assertEqual(config.endpoints[0].options.port, port)
        with elk.Context.build(dataclasses.replace(config, check_only=True)) as ctx:
            self.assertEqual(ctx.find_device(7).get_value("p0"), 42)
        with self.assertRaises(ElkError) as caught:
            elk.load_config_text("(device \"dev-6\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (statik 1) (access private)))")
        self.assertEqual(caught.exception.status, elk.Status.CONFIG)

    def test_config_errors_name_their_line(self):
        text = "(device \"dev-7\" (id (modbus 1)))\n(endpoint \"ep\"\n  (port 0))\n"
        with self.assertRaises(ElkError) as caught:
            elk.load_config_text(text)
        self.assertEqual(str(caught.exception), "line 3: (port 0): must be between 1 and 65535")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "plc.scm"
            path.write_text(text)
            with self.assertRaises(ElkError) as caught:
                elk.load_config(path)
            self.assertEqual(str(caught.exception), f"{path}:3: (port 0): must be between 1 and 65535")

    def test_running_endpoints(self):
        with elk.Context() as ctx:
            self.assertEqual(ctx.running_endpoints, [])
        config = elk.load_config_text(CONFIG.format(port=1502))
        with elk.Context.build(dataclasses.replace(config, check_only=True)) as ctx:
            endpoint = ctx.serve(EndpointOptions(port=0, name="ep-1"))
            running = ctx.running_endpoints
            self.assertEqual(len(running), 1)
            self.assertGreater(endpoint.port, 0)
            self.assertEqual(running[0].port, endpoint.port)
            endpoint.close()
            self.assertEqual(ctx.running_endpoints, [])

    def test_load_config_error_carries_the_loader_message(self):
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "bad.scm"
            bad.write_text("(device \"dev-8\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (statik 1) (access private)))")
            with self.assertRaisesRegex(ElkError, "unknown option 'statik'") as caught:
                elk.load_config(bad)
            self.assertEqual(caught.exception.status, elk.Status.CONFIG)

    def test_rs485_options(self):
        opts = elk.EndpointOptions(link="serial", framing="rtu", path="/dev/ttyUSB0",
                                    rs485=elk.Rs485Options("kernel", rts_active_low=True,
                                                              rts_delay_before_us=1500, rts_delay_after_us=100000))
        c, _keep = opts._to_c()
        back = elk.EndpointOptions._from_c(c)
        self.assertEqual(back.rs485, elk.Rs485Options(elk.Rs485.KERNEL, True, 1500, 100000))
        self.assertEqual(elk.EndpointOptions().rs485, elk.Rs485Options())
        self.assertEqual(elk.EndpointOptions().rs485.mode, elk.Rs485.OFF)
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0)
            ctx.find_device(1).add_endpoint("ep")
            ctx.check_endpoint(link="serial", framing="rtu", path="/dev/ttyUSB0", name="ep",
                               rs485=elk.Rs485Options("kernel"))
            with self.assertRaises(ElkError) as caught:
                ctx.check_endpoint(link="tcp", port=0, name="ep", rs485=elk.Rs485Options("kernel"))
            self.assertEqual(caught.exception.status, elk.Status.INVALID)
            with self.assertRaises(ElkError):
                ctx.check_endpoint(link="serial", framing="rtu", path="/dev/ttyUSB0", name="ep",
                                 rs485=elk.Rs485Options("kernel", rts_delay_before_us=100001))

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a PTY")
    def test_rs485_refused_by_a_pty(self):
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0)
            ctx.find_device(1).add_endpoint("ep")
            with self.assertRaisesRegex(ElkError, "RS-485") as caught:
                ctx.serve(link="serial", framing="rtu", path=os.ttyname(slave), baud=19200, name="ep",
                          rs485=elk.Rs485Options("kernel"))
            self.assertEqual(caught.exception.status, elk.Status.SERIAL)

    def test_rs485_rts_mode_and_callback(self):
        self.assertEqual(elk.Rs485.RTS, 2)
        calls = []
        opts = elk.EndpointOptions(link="serial", framing="rtu", path="/dev/ttyUSB0", name="ep",
                                    rs485=elk.Rs485Options("rts", rts_delay_before_us=500, set_rts=calls.append))
        c, _keep = opts._to_c()
        self.assertTrue(bool(c.link.serial.rs485.set_rts))
        c.link.serial.rs485.set_rts(None, True)  # the trampoline, as the library would call it
        c.link.serial.rs485.set_rts(None, False)
        self.assertEqual(calls, [True, False])
        back = elk.EndpointOptions._from_c(c)
        self.assertEqual(back.rs485.mode, elk.Rs485.RTS)
        self.assertEqual(back.rs485.rts_delay_before_us, 500)
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0)
            ctx.find_device(1).add_endpoint("ep")
            ctx.check_endpoint(opts)
            ctx.check_endpoint(link="serial", framing="ascii", path="/dev/ttyUSB0", name="ep", rs485=elk.Rs485Options("rts"))
            for bad in (dict(link="tcp", port=0, name="ep", rs485=elk.Rs485Options("rts")),
                        dict(link="pty", framing="rtu", name="ep", rs485=elk.Rs485Options("rts")),
                        dict(link="serial", framing="rtu", path="/dev/ttyUSB0", name="ep",
                             rs485=elk.Rs485Options("kernel", set_rts=calls.append)),
                        dict(link="serial", framing="rtu", path="/dev/ttyUSB0", name="ep",
                             rs485=elk.Rs485Options("off", set_rts=calls.append))):
                with self.assertRaises(ElkError) as caught:
                    ctx.check_endpoint(**bad)
                self.assertEqual(caught.exception.status, elk.Status.INVALID)
            with self.assertRaises(ElkError):
                ctx.check_endpoint(link="serial", framing="rtu", path="/dev/ttyUSB0", name="ep",
                                 rs485=elk.Rs485Options("rts", set_rts="not callable"))

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a PTY")
    @unittest.skipIf(sys.platform.startswith("freebsd"),
                     "a FreeBSD PTY accepts the modem-line ioctls (TIOCMBIS/TIOCMBIC), so RTS is not refused")
    def test_rs485_rts_without_callback_refused_by_a_pty(self):
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0)
            ctx.find_device(1).add_endpoint("ep")
            with self.assertRaisesRegex(ElkError, "RS-485 RTS") as caught:
                ctx.serve(link="serial", framing="rtu", path=os.ttyname(slave), baud=19200, name="ep",
                          rs485=elk.Rs485Options("rts"))
            self.assertEqual(caught.exception.status, elk.Status.SERIAL)

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a PTY")
    @unittest.skipUnless(sys.platform.startswith("linux"),
                         "the endpoint waits for the reply to drain before releasing RTS, and a macOS/BSD PTY "
                         "keeps it queued until the master reads, which this test does only inside the callback")
    def test_rs485_rts_callback_brackets_the_reply(self):
        import fcntl
        master, slave = os.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        flags = fcntl.fcntl(master, fcntl.F_GETFL)
        fcntl.fcntl(master, fcntl.F_SETFL, flags | os.O_NONBLOCK)
        received = bytearray()
        events = []

        def set_rts(transmit):
            # Called inside the endpoint step: look at the bus from here.
            try:
                received.extend(os.read(master, 256))
            except BlockingIOError:
                pass
            events.append((transmit, time.monotonic(), len(received)))

        before_us, after_us = 4000, 3000
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0, "u16", 7)
            ctx.find_device(1).add_endpoint("ep")
            endpoint = ctx.serve(link="serial", framing="rtu", path=os.ttyname(slave), baud=19200, name="ep",
                               rs485=elk.Rs485Options("rts", rts_delay_before_us=before_us,
                                                         rts_delay_after_us=after_us, set_rts=set_rts))
            self.assertEqual([e[0] for e in events], [False])  # open: receive state
            body = bytes([1, 3, 0, 0, 0, 1])
            crc = 0xFFFF
            for byte in body:
                crc ^= byte
                for _ in range(8):
                    crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
            os.write(master, body + struct.pack("<H", crc))
            deadline = time.monotonic() + 3
            while len(events) < 3 and time.monotonic() < deadline:
                endpoint.step(5)
            self.assertEqual([e[0] for e in events], [False, True, False])
            self.assertEqual(events[1][2], 0)  # nothing on the bus before RTS went up
            self.assertEqual(events[2][2], 7)  # the whole reply before it went down
            air = 7 * 10 / 19200
            self.assertGreaterEqual(events[2][1] - events[1][1], (before_us + after_us) / 1e6 + air - 0.0005)

    def test_check_endpoint_and_status(self):
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0)
            ctx.find_device(1).add_endpoint("ep")
            ctx.check_endpoint(link="udp", port=0, name="ep")
            with self.assertRaises(ElkError):
                ctx.check_endpoint(link="serial", framing="rtu", name="ep")  # needs a path
            blocker = socket.socket()
            blocker.bind(("127.0.0.1", 0))
            blocker.listen()
            self.addCleanup(blocker.close)
            with self.assertRaises(ElkError) as caught:
                ctx.serve(port=blocker.getsockname()[1], name="ep")
            self.assertEqual(caught.exception.status, elk.Status.LISTEN)

    def test_tui_interval_is_validated(self):
        with elk.Context() as ctx:
            for interval_ms in (0, 10, 60000):
                ctx.set_tui(interval_ms)
            with self.assertRaises(ElkError):
                ctx.set_tui(5)
            with self.assertRaises(ElkError):
                ctx.set_tui(60001)


class BuildTest(unittest.TestCase):
    def test_build_creates_devices_points_faults_and_endpoint(self):
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(
                name="pump",
                ids=7,
                points=[
                    {"name": "level", "modbus": ("holding", 0), "value": 42},
                    {"modbus": ("input", 3), "value": 9},
                ],
                endpoints=["ep"],
                faults={"delay": {"percent": 100, "delay_ms": 10}},
            )],
            endpoints=[EndpointOptions(name="ep", port=0)],
        ))
        self.addCleanup(ctx.close)
        self.assertEqual(len(ctx.devices), 1)
        dev = ctx.devices[0]
        self.assertEqual(dev.get_value("level"), 42)
        self.assertEqual(dev.get_value("input-3"), 9)
        self.assertEqual(dev.info().faults["delay"].delay_ms, 10)
        self.assertEqual(len(ctx.running_endpoints), 1)
        self.assertNotEqual(ctx.running_endpoints[0].port, 0)

    def test_build_check_only_creates_no_endpoint(self):
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(name="pump", ids=7, endpoints=["ep"])],
            endpoints=[EndpointOptions(name="ep", port=0)],
            check_only=True,
        ))
        self.addCleanup(ctx.close)
        self.assertEqual(len(ctx.devices), 1)
        self.assertEqual(len(ctx.running_endpoints), 0)

    def test_build_compiles_machines_point_actions_and_defined_actions(self):
        counter = ('(define-action "counter" (param step 1) (var n 0) '
                   '(set! n (+ n step)) (set! self n))')
        machine = ("(machine lamp (initial off)"
                   " (state off (on-enter (set! (discrete 0) #f)))"
                   " (state on (on-enter (set! (discrete 0) #t)))"
                   " (transition off on (when (coil 0)))"
                   " (transition on off (when (not (coil 0)))))")
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(
                name="d", ids=1, endpoints=["ep"],
                points=[
                    {"name": "reads", "modbus": ("holding", 0), "value": 0},
                    {"name": "switch", "modbus": ("coil", 0), "type": "bool"},
                    {"name": "lamp", "modbus": ("discrete", 0), "type": "bool"},
                ],
                machines=[machine],
                point_actions=[("reads", "read", "(counter (step 5))")],
            )],
            endpoints=[EndpointOptions(name="ep", port=0)],
            defined_actions=[counter],
        ))
        self.addCleanup(ctx.close)
        port = ctx.endpoints[0].port
        ctx.endpoints[0].start()
        with elk.Client(port=port) as plc:
            self.assertEqual(plc.read("holding", 0, "u16"), 5)
            self.assertEqual(plc.read("holding", 0, "u16"), 10)

    def test_function_cases_and_custom_fault_scripts_are_config_text(self):
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(
                name="d", ids=1, endpoints=["ep"],
                points=[{"name": "a", "modbus": ("holding", 0), "value": 11},
                        {"name": "b", "modbus": ("holding", 1), "value": 22}],
                functions=[elk.BuildFunction("hello", modbus=0x41, cases='(on (modbus "01") (reply "AA BB"))')],
                custom_faults=[{"name": "freeze", "point": "b", "script": "(set! (holding 1) 777)"}],
            )],
            endpoints=[EndpointOptions(name="ep", port=0)],
        ))
        self.addCleanup(ctx.close)
        ctx.endpoints[0].start()
        with elk.Client(port=ctx.endpoints[0].port) as plc:
            self.assertEqual(plc.read("holding", 1, "u16"), 777)
            self.assertEqual(plc.request(0x41, b"\x01"), b"\xaa\xbb")
        dev = ctx.devices[0]
        with self.assertRaises(ElkError):
            dev.add_function("none", modbus=0x42)               # neither a callback nor cases
        with self.assertRaises(ElkError) as raised:
            dev.add_function("bad", modbus=0x42, cases='(on (modbus "01") (frobnicate))')
        self.assertIn("function 'bad'", str(raised.exception))
        with self.assertRaises(ElkError):
            dev.set_custom_fault("both", lambda *a: 0, script="(set! (holding 0) 1)")

    def test_build_reports_a_bad_script_with_the_device(self):
        with self.assertRaises(ElkError) as raised:
            elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(
                name="d", ids=1, points=[{"name": "p", "modbus": ("holding", 0)}],
                point_actions=[("p", "read", "(nope)")])]))
        self.assertIn("devices[d]", str(raised.exception))
        self.assertIn("unknown action nope", str(raised.exception))
        with self.assertRaises(ElkError):
            elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(
                name="d", ids=1, point_actions=[("p", "sideways", "(set! self 1)")])]))

    def test_build_sets_endpoint_faults(self):
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(name="d", ids=1, endpoints=["ep"])],
            endpoints=[elk.BuildEndpoint(
                EndpointOptions(name="ep", port=0),
                faults={"delay": {"percent": 100, "delay_ms": 15}},
            )],
        ))
        self.addCleanup(ctx.close)
        self.assertEqual(ctx.endpoints[0].fault("delay"), {"percent": 100, "delay_ms": 15})

    def test_build_closes_a_half_built_context_on_failure(self):
        with self.assertRaises(ElkError):
            elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(points=[
                {"modbus": ("holding", 0)},
                {"modbus": ("holding", 0)},
            ])]))

    def test_build_declares_remotes(self):
        ctx = elk.Context.build(elk.BuildDesc(
            remotes=[elk.BuildRemote("plc", {"port": 4242, "unit": 3})],
        ))
        self.addCleanup(ctx.close)
        self.assertEqual([r.name for r in ctx.remotes], ["plc"])
        self.assertEqual(ctx.remote("plc").unit_id, 3)

    def test_build_declares_gateway_devices(self):
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(name="gw", gateway="plc", gateway_unit=2)],
            remotes=[elk.BuildRemote("plc", {"port": 4242, "unit": 1})],
        ))
        self.addCleanup(ctx.close)
        info = ctx.devices[0].info()
        self.assertEqual((info.gateway, info.gateway_unit), ("plc", 2))

    def test_build_declares_functions(self):
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(name="d", ids=1, functions=[
                elk.BuildFunction("echo", lambda call: call.modbus.data, modbus=0x64)])],
        ))
        self.addCleanup(ctx.close)
        self.assertEqual(ctx.devices[0].info().functions, [elk.FunctionInfo("echo", 0x64)])

    def test_build_declares_tables_and_identity(self):
        ctx = elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(
            name="d", ids=1,
            file_records=[(4, 7, [11, 12])],
            fifos=[(100, [1, 2, 3]), (101, [])],
            canopen_objects=[(1, 0x1000, 0, b"\x92\x01")],
            device_id_objects={elk.IdObject.VENDOR_NAME: "acme", 0x80: "extra"},
        )]))
        self.addCleanup(ctx.close)
        dev = ctx.devices[0]
        self.assertEqual(dev.read_file_records(4, 7, 2), [11, 12])
        self.assertEqual(dev.read_canopen(1, 0x1000, 0, 2), b"\x92\x01")
        with self.assertRaisesRegex(elk.ElkError, r"devices\[d\]\.device_id_objects\[0\]"):
            elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(name="d", device_id_objects={9: "x"})]))

    def test_build_declares_custom_faults(self):
        def handler(dev, target, access, fired):
            return None
        ctx = elk.Context.build(elk.BuildDesc(
            devices=[elk.BuildDevice(name="d", ids=1, custom_faults=[{"name": "cf", "handler": handler}])],
        ))
        self.addCleanup(ctx.close)
        self.assertEqual([f.name for f in ctx.devices[0].custom_faults()], ["cf"])

    def test_build_names_a_failing_point_by_name(self):
        with self.assertRaises(ElkError) as cm:
            elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(name="boiler", points=[
                {"name": "first", "modbus": ("holding", 0)},
                {"name": "second", "modbus": ("holding", 0)},
            ])]))
        self.assertIn("devices[boiler].points[second]", str(cm.exception))

    def test_build_rejects_unknown_fault_options(self):
        # A misspelt key must not silently install the fault with its defaults (here: drop everything).
        with self.assertRaisesRegex(ElkError, "fault 'delay': unknown option 'percentage'"):
            elk.Context.build(elk.BuildDesc(
                devices=[elk.BuildDevice(name="d", ids=1, faults={"delay": {"percentage": 1}})],
            ))
        with self.assertRaisesRegex(ElkError, "fault 'drop': unknown option 'percentage'"):
            elk.Context.build(elk.BuildDesc(
                devices=[elk.BuildDevice(name="d", ids=1, endpoints=["ep"])],
                endpoints=[elk.BuildEndpoint(EndpointOptions(name="ep", port=0),
                                             faults={"drop": {"percentage": 1}})],
            ))
        with self.assertRaisesRegex(ElkError, "fault 'delay': expected a dictionary"):
            elk.Context.build(elk.BuildDesc(devices=[elk.BuildDevice(name="d", ids=1, faults={"delay": 5})]))

    def test_build_rejects_unknown_endpoint_and_remote_options(self):
        with self.assertRaisesRegex(ElkError, "invalid endpoint option.*prot"):
            elk.Context.build(elk.BuildDesc(
                devices=[elk.BuildDevice(name="d", ids=1, endpoints=["ep"])],
                endpoints=[{"name": "ep", "prot": 0}],
            ))
        with self.assertRaisesRegex(ElkError, "remote 'plc': unknown option 'prot'.*ClientOptions") as raised:
            elk.Context.build(elk.BuildDesc(remotes=[elk.BuildRemote("plc", {"prot": 4242})]))
        self.assertNotIn("_client_options", str(raised.exception))

    def test_build_closes_a_half_built_context_on_a_bad_remote(self):
        with self.assertRaises(ElkError):
            elk.Context.build(elk.BuildDesc(
                remotes=[elk.BuildRemote("plc", {"port": 4242, "unit": 0})],
            ))


class EndpointTest(unittest.TestCase):
    def test_tcp_with_background_thread(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 100)
            dev.add_point("holding", 1, "u16", 5)
            dev.add_endpoint("ep")
            endpoint = ctx.serve(port=0, name="ep").start()
            port = endpoint.port
            with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 1, 0, 2), [100, 5])
                dev.set_value("holding-0", 200)
                self.assertEqual(mbap_read(sock, 1, 0), [200])
                dev.write("holding", 1, [300])  # register 0 is host-owned after set_value
                self.assertEqual(mbap_read(sock, 1, 1), [300])
                self.assertEqual(mbap_read(sock, 1, 50), ("exception", 2))
                self.assertEqual(mbap_read(sock, 9, 0), ("exception", 11))
            text = endpoint.metrics()
            self.assertIn("elk_requests_total", text)
            self.assertIsNone(endpoint.pty_name)
            with self.assertRaisesRegex(ElkError, "already started"):
                endpoint.start()
            endpoint.close()
            endpoint.close()
            with self.assertRaisesRegex(ElkError, "closed"):
                endpoint.step()
            self.assertIsNone(endpoint._thread)

    def test_port_zero_reports_the_port_the_os_picked(self):
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0, "u16", 5)
            ctx.find_device(1).add_endpoint("ep")
            for transport in ("tcp", "rtu-tcp", "ascii-tcp", "udp", "rtu-udp", "ascii-udp"):
                with self.subTest(transport=transport):
                    with ctx.serve(port=0, name="ep", http_address="127.0.0.1", http_port=0,
                                   **pair(transport)).start() as endpoint:
                        self.assertGreater(endpoint.port, 0)
                        self.assertGreater(endpoint.http_port, 0)
                        self.assertNotEqual(endpoint.port, endpoint.http_port)
                        self.assertEqual(ctx.running_endpoints[0].port, endpoint.port)
                        self.assertTrue(elk.probe(EndpointOptions(port=endpoint.port, **pair(transport)), 1, 2000))

    def test_udp(self):
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0, "u16", 77)
            ctx.find_device(1).add_endpoint("ep")
            with ctx.serve(link="udp", port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                    s.settimeout(2)
                    s.sendto(struct.pack(">HHHBBHH", 1, 0, 6, 1, 3, 0, 1), ("127.0.0.1", port))
                    reply, _ = s.recvfrom(256)
                self.assertEqual(struct.unpack(">H", reply[9:11])[0], 77)

    def test_manual_step_and_run(self):
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0, "u16", 9)
            ctx.find_device(1).add_endpoint("ep")
            endpoint = ctx.serve(port=0, name="ep")
            port = endpoint.port
            self.assertEqual(endpoint.step(0), 0)
            runner = threading.Thread(target=endpoint.run)
            runner.start()
            with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 1, 0), [9])
            endpoint.stop()
            runner.join(5)
            self.assertFalse(runner.is_alive())

    def test_probe(self):
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0)
            ctx.find_device(1).add_endpoint("ep")
            options = EndpointOptions(port=0, name="ep")
            with ctx.serve(options).start() as endpoint:
                options.port = endpoint.port
                self.assertTrue(elk.probe(options, 1, timeout_ms=2000))
                elk.probe_or_raise(options, 1)
        self.assertFalse(elk.probe(options, 1, timeout_ms=300))
        with self.assertRaises(ElkError):
            elk.probe_or_raise(options, 1, timeout_ms=300)

    def test_two_servers_with_ids(self):
        with elk.Context() as ctx:
            d1 = ctx.add_device(1)
            d1.add_point("holding", 0, "u16", 11)
            d1.add_endpoint("a")
            d2 = ctx.add_device(1)
            d2.add_point("holding", 0, "u16", 22)
            d2.add_endpoint("b")
            with self.assertRaisesRegex(ElkError, "unit id"):
                ctx.add_device(1).add_endpoint("a")
            with ctx.serve(EndpointOptions(port=0, name="a")).start() as a, \
                    ctx.serve(EndpointOptions(port=0, name="b")).start() as b:
                for port, value in ((a.port, 11), (b.port, 22)):
                    with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                        self.assertEqual(mbap_read(sock, 1, 0), [value])

    def test_rtu_timing(self):
        t35, gap = elk.rtu_timing(9600)
        self.assertGreater(t35, 0)
        self.assertEqual(elk.rtu_timing(0), (0, 20))
        self.assertEqual(elk.rtu_timing(9600, 7).gap_ms, 7)
        self.assertGreater(gap, 0)

    def test_invalid_options(self):
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0)
            with self.assertRaisesRegex(ElkError, "invalid link"):
                ctx.serve(link="carrier-pigeon")
            with self.assertRaisesRegex(ElkError, "invalid endpoint option"):
                ctx.serve(nonsense=1)
            with self.assertRaises(ElkError):
                ctx.serve(port=70000)
            self.assertEqual(len(ctx), 1)

    def test_close_context_joins_threads(self):
        ctx = elk.Context()
        dev = ctx.add_device(1)
        dev.add_point("holding", 0)
        dev.add_endpoint("ep-1")
        dev.add_endpoint("ep-2")
        endpoints = [ctx.serve(port=0, name=ep_id).start() for ep_id in ("ep-1", "ep-2")]
        threads = [s._thread for s in endpoints]
        ctx.close()
        for t in threads:
            self.assertFalse(t.is_alive())
        self.assertTrue(all(s.closed for s in endpoints))


class LogTest(unittest.TestCase):
    def tearDown(self):
        elk.set_log_sink(None)
        elk.set_log_format("text")
        elk.set_log_level("info")

    def test_json_sink(self):
        lines = []
        elk.set_log_sink(lambda level, msg: lines.append((level, msg)))
        elk.set_log_format("json")
        elk.set_log_level("debug")
        with elk.Context() as ctx:
            ctx.add_device(1).add_point("holding", 0, "u16", 3)
            ctx.find_device(1).add_endpoint("ep")
            with ctx.serve(port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    mbap_read(sock, 1, 0)
        self.assertTrue(lines)
        parsed = [json.loads(msg) for _, msg in lines]
        self.assertTrue(all("level" in p and "msg" in p for p in parsed))
        self.assertTrue(any(p.get("event") for p in parsed))
        with self.assertRaises(ElkError):
            elk.set_log_level("loud")


class ActionParamTest(unittest.TestCase):
    CONFIG = ('(endpoint "ep-9" (port 15031))'
              '(define-action "gate" (param on #t) (param level 1.5) (set! self (if on level 0)))'
              '(device "dev-10" (id (modbus 1))'
              ' (point "reg" (id (modbus (holding 0))) (static 0) (on-read (gate)) (access read-only))'
              ' (point "bit" (id (modbus (coil 4))) (static #f) (on-write (set! self #f))))')

    def load(self, tmp):
        path = Path(tmp) / "actions.scm"
        path.write_text(self.CONFIG)
        return elk.Context.build(dataclasses.replace(elk.load_config(path), check_only=True))

    def test_actions_listing_and_param_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp, self.load(tmp) as ctx:
            dev = ctx.find_device(1)
            actions = dev.actions()
            self.assertEqual([(a.space, a.address, a.event, a.name) for a in actions],
                             [(elk.Space.COIL, 4, "write", ""), (elk.Space.HOLDING, 0, "read", "gate")])
            self.assertEqual(actions[0].params, {})
            self.assertEqual(actions[1].params, {"on": True, "level": 1.5})
            dev.set_action_param("reg", "read", "level", 7)
            self.assertEqual(dev.get_action_param("reg", "read", "level"), 7.0)
            dev.set_action_param("reg", "read", "on", False)
            self.assertIs(dev.get_action_param("reg", "read", "on"), False)
            dev.set_action_param("reg", "read", "on", 1)
            self.assertEqual(dev.actions()[1].params, {"on": True, "level": 7.0})

    def test_param_errors(self):
        with tempfile.TemporaryDirectory() as tmp, self.load(tmp) as ctx:
            dev = ctx.find_device(1)
            for args, text in ((("reg", "read", "nope", 1), "no parameter 'nope'"),
                               (("reg", "write", "on", 1), "no parameter 'on'"),
                               (("reg", "read", "on", 2), "is a boolean"),
                               (("reg", "read", "level", float("nan")), "finite")):
                with self.assertRaisesRegex(ElkError, text) as caught:
                    dev.set_action_param(*args)
                self.assertEqual(caught.exception.status, elk.Status.INVALID)
            with self.assertRaises(ElkError):
                dev.set_action_param("reg", "later", "on", 1)
            with self.assertRaisesRegex(ElkError, "no point"):
                dev.get_action_param("nosuch", "read", "on")

    def test_http_actions(self):
        import urllib.request
        with elk.serve(config_text=self.CONFIG, port=0, http_address="127.0.0.1",
                          http_port=0, http_control=True) as srv:
            base = f"http://127.0.0.1:{srv.endpoint.http_port}/api/devices/1/actions"
            req = urllib.request.Request(base + "/holding/0/read", method="PUT",
                                         data=b'{"name":"level","value":3}',
                                         headers={"Content-Type": "application/json"})
            urllib.request.urlopen(req, timeout=5).close()
            self.assertEqual(srv.device(1).get_action_param("reg", "read", "level"), 3.0)
            with urllib.request.urlopen(base, timeout=5) as r:
                listing = json.load(r)
            self.assertIsNone(listing["next"])
            self.assertEqual(listing["actions"][1]["params"][1], {"name": "level", "type": "number", "value": 3})


class ControlApiTest(unittest.TestCase):
    def test_http_control(self):
        import urllib.request
        with elk.serve(config_text=SERVED_DEVICES, port=0, http_address="127.0.0.1",
                          http_port=0, http_control=True) as srv:
            base = f"http://127.0.0.1:{srv.endpoint.http_port}/api/devices"
            with urllib.request.urlopen(base, timeout=5) as r:
                devices = json.load(r)
            self.assertEqual(devices[0]["unit"], 7)
            self.assertEqual(devices[0]["name"], "cfg")
            srv.device(7).set_value("p0", 55)
            with urllib.request.urlopen(base + "/7/holding/0", timeout=5) as r:
                self.assertEqual(json.load(r), {"values": [55]})

    def test_http_value_write_and_release(self):
        import urllib.error
        import urllib.request
        with elk.serve(config_text=SERVED_DEVICES, port=0, http_address="127.0.0.1",
                          http_port=0, http_control=True) as srv:
            url = f"http://127.0.0.1:{srv.endpoint.http_port}/api/devices/7/holding/0/value"
            urllib.request.urlopen(urllib.request.Request(url, method="PUT", data=b'{"value":9}'), timeout=5).close()
            self.assertTrue(srv.device(7).points()[0].pinned)
            urllib.request.urlopen(urllib.request.Request(url, method="DELETE"), timeout=5).close()
            self.assertFalse(srv.device(7).points()[0].pinned)
            with self.assertRaises(urllib.error.HTTPError) as caught:  # nothing held now
                urllib.request.urlopen(urllib.request.Request(url, method="DELETE"), timeout=5)
            self.assertEqual(caught.exception.code, 422)


    def test_http_adds_and_removes_devices(self):
        import urllib.error
        import urllib.request

        def call(method, path, body=None):
            req = urllib.request.Request(base + path, method=method,
                                         data=None if body is None else json.dumps(body).encode())
            try:
                with urllib.request.urlopen(req, timeout=5) as r:
                    return r.status, json.load(r)
            except urllib.error.HTTPError as e:
                return e.code, json.load(e)

        with elk.serve(config_text=SERVED_DEVICES, port=0, http_address="127.0.0.1",
                          http_port=0, http_control=True) as srv:
            base = f"http://127.0.0.1:{srv.endpoint.http_port}/api"
            self.assertEqual(call("POST", "/devices", {"unit": 40, "name": "extra"})[0], 201)
            self.assertEqual(srv.device(40).name, "extra")
            self.assertEqual(call("POST", "/devices", {"unit": 40})[0], 409)
            self.assertEqual(call("POST", "/devices", {"unit": 41})[0], 201)
            self.assertEqual(srv.device(41).name, "unit-41")
            self.assertEqual(call("DELETE", "/devices/41")[0], 200)
            self.assertEqual(call("DELETE", "/devices/41")[0], 404)
            # The device the endpoint serves cannot be removed while it runs.
            status, body = call("DELETE", "/devices/7")
            self.assertEqual(status, 422)
            self.assertIn("endpoint", body["error"])
            # Points: added and removed by name, on a device that no endpoint serves yet.
            self.assertEqual(call("POST", "/devices/40/points", {"name": "temp", "space": "holding", "address": 2,
                                                         "type": "float32", "value": 21.5, "unit": "degC",
                                                         "min": 0, "max": 100})[0], 201)
            info = srv.device(40).points()[0]
            self.assertEqual((info.name, info.space, info.address, info.unit, info.range),
                             ("temp", elk.Space.HOLDING, 2, "degC", (0.0, 100.0)))
            self.assertEqual(srv.device(40).get_value("temp"), 21.5)
            self.assertEqual(call("POST", "/devices/40/points", {"name": "temp", "type": "u16"})[0], 422)  # taken
            self.assertEqual(call("POST", "/devices/40/points", {"name": "free", "type": "u16", "value": 3})[0], 201)
            self.assertEqual(srv.device(40).get_value("free"), 3)
            self.assertEqual(call("POST", "/devices/40/points", {"name": "bad", "type": "nope"})[0], 400)
            self.assertEqual(call("DELETE", "/devices/40/points/temp")[0], 200)
            self.assertEqual(call("DELETE", "/devices/40/points/temp")[0], 422)
            self.assertEqual(call("POST", "/devices/99/points", {"name": "a", "type": "u16"})[0], 404)
            # Functions: listed for a device no endpoint serves; the cases text travels as a JSON string.
            cases = '(on (modbus "01") (reply "AA BB"))'
            self.assertEqual(call("POST", "/devices/40/functions", {"name": "hello", "code": 65, "cases": cases})[0], 201)
            self.assertEqual(call("GET", "/devices/40/functions")[1]["functions"],
                             [{"name": "hello", "code": 65, "cases": 1, "callback": False}])
            self.assertEqual(call("POST", "/devices/40/functions", {"name": "hello", "code": 66, "cases": cases})[0], 422)
            self.assertEqual(call("POST", "/devices/40/functions", {"name": "bad", "code": 66, "cases": "(frobnicate)"})[0], 422)
            self.assertEqual(call("DELETE", "/devices/40/functions/hello")[0], 200)
            self.assertEqual(call("DELETE", "/devices/40/functions/hello")[0], 422)
            self.assertEqual(call("GET", "/devices/40/functions")[1], {"functions": []})
            # Endpoints: opened by name on a free port for the devices assigned to it; removed again.
            ctx = srv.context
            self.assertEqual(call("PUT", "/devices/40/endpoints/extra")[0], 201)
            self.assertEqual(call("POST", "/endpoints", {"name": "extra", "link": "tcp", "framing": "mbap",
                                                              "address": "127.0.0.1", "port": free_port()})[0], 201)
            self.assertEqual(call("POST", "/endpoints", {"name": "extra", "port": 1})[0], 409)
            self.assertIn("extra", [e["name"] for e in json.load(urllib.request.urlopen(base + "/endpoints", timeout=5))])
            self.assertEqual(call("DELETE", "/endpoints/extra")[0], 200)
            for _ in range(50):  # it closes when the step that answered ends
                names = [e["name"] for e in json.load(urllib.request.urlopen(base + "/endpoints", timeout=5))]
                if "extra" not in names:
                    break
                time.sleep(0.02)
            self.assertNotIn("extra", names)
            self.assertEqual(call("DELETE", "/endpoints/nope")[0], 404)
            self.assertEqual(call("DELETE", "/endpoints/ep")[0], 409)  # the one answering
            self.assertEqual(call("POST", "/endpoints", {"name": "bad", "link": "pty"})[0], 400)
            # Remotes: a PLC the context is the master of (nothing needs to listen there yet).
            self.assertEqual(call("POST", "/remotes", {"name": "plc", "link": "tcp", "address": "127.0.0.1",
                                                            "port": free_port(), "unit": 3})[0], 201)
            self.assertEqual([r.name for r in ctx.remotes], ["plc"])
            self.assertEqual(call("POST", "/remotes", {"name": "plc", "unit": 3})[0], 409)
            self.assertEqual(call("DELETE", "/remotes/plc")[0], 200)
            self.assertEqual(call("DELETE", "/remotes/plc")[0], 404)
            # Modbus objects: a FIFO, file records and a CANopen object, added and removed by their ids.
            self.assertEqual(call("PUT", "/devices/40/modbus/fifo/3", {"values": [1, 2, 3]})[0], 201)
            self.assertEqual(call("PUT", "/devices/40/modbus/fifo/3", {"values": []})[0], 422)  # taken
            self.assertEqual(call("DELETE", "/devices/40/modbus/fifo/3")[0], 200)
            self.assertEqual(call("DELETE", "/devices/40/modbus/fifo/3")[0], 422)
            self.assertEqual(call("PUT", "/devices/40/modbus/fifo/3", {"values": [0] * 32})[0], 400)
            self.assertEqual(call("PUT", "/devices/40/modbus/files/4/10", {"values": [7, 8]})[0], 201)
            self.assertEqual(srv.device(40).read_file_records(4, 10, 2), [7, 8])
            self.assertEqual(call("DELETE", "/devices/40/modbus/files/4/10")[0], 200)
            self.assertEqual(call("PUT", "/devices/40/modbus/files/4/10000", {"values": [1]})[0], 400)
            self.assertEqual(call("PUT", "/devices/40/modbus/canopen/5/8192/1", {"values": [1, 2, 255]})[0], 201)
            self.assertEqual(srv.device(40).read_canopen(5, 0x2000, 1, 3), bytes([1, 2, 255]))
            self.assertEqual(call("PUT", "/devices/40/modbus/canopen/5/8192/1", {"values": [256]})[0], 400)
            self.assertEqual(call("PUT", "/devices/40/modbus/canopen/200/1/1", {"values": [1]})[0], 400)
            self.assertEqual(call("DELETE", "/devices/40/modbus/canopen/5/8192/1")[0], 200)
            self.assertEqual(call("PUT", "/devices/40/modbus/nothing/1", {"values": []})[0], 404)
            # An assignment is by name: a device is served by an endpoint that opens later under it.
            self.assertEqual(call("PUT", "/devices/40/endpoints/later")[0], 201)
            self.assertEqual(call("DELETE", "/devices/40/endpoints/later")[0], 200)
            self.assertEqual(call("DELETE", "/devices/40/endpoints/later")[0], 422)

    def test_http_ui(self):
        import urllib.error
        import urllib.request
        with elk.serve(config_text=SERVED_DEVICES, port=0, http_address="127.0.0.1",
                          http_port=0, http_ui=True,
                          http_allowed_hosts=["sim.lab", "elk"]) as srv:
            base = f"http://127.0.0.1:{srv.endpoint.http_port}"
            with urllib.request.urlopen(base + "/", timeout=5) as r:
                page = r.read().decode()
                self.assertTrue(r.headers["Content-Type"].startswith("text/html"))
                self.assertIn("frame-ancestors 'none'", r.headers["Content-Security-Policy"])
            self.assertTrue(page.startswith("<!doctype html>"))
            # http_ui implies the control API it uses.
            with urllib.request.urlopen(base + "/api/devices", timeout=5) as r:
                self.assertEqual(json.load(r)[0]["unit"], 7)
            for host, ok in (("sim.lab", True), ("ELK:80", True), ("evil.example", False)):
                req = urllib.request.Request(base + "/api/devices", headers={"Host": host})
                if ok:
                    urllib.request.urlopen(req, timeout=5).close()
                else:
                    with self.assertRaises(urllib.error.HTTPError) as cm:
                        urllib.request.urlopen(req, timeout=5)
                    self.assertEqual(cm.exception.code, 403)
        with self.assertRaisesRegex(ElkError, "allowed hosts"):
            with elk.serve(config_text=SERVED_DEVICES, port=0, http_address="127.0.0.1",
                              http_port=0, http_allowed_hosts="a b"):
                pass


class ServeHelperTest(unittest.TestCase):
    def test_point_notes(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 5, note="Setpoint")
            dev.add_point("holding", 1, "u16", 6)
            self.assertEqual([p.note for p in dev.points()], ["Setpoint", ""])
            with self.assertRaisesRegex(ElkError, "note"):
                dev.add_point("holding", 2, "u16", 6, note="x" * 128)

    def test_units(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "f32", 1.5, unit="m3/h")
            dev.add_point("holding", 2, "u16", 6)
            self.assertEqual([p.unit for p in dev.points()], ["m3/h", ""])
            with self.assertRaisesRegex(ElkError, "numeric"):
                dev.add_point("coil", 0, "bool", False, unit="bar")
            with self.assertRaisesRegex(ElkError, "15 bytes"):
                dev.add_point("holding", 5, "u16", 1, unit="x" * 16)

    def test_ranges(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 37, range=(10, 90))
            dev.add_point("holding", 1, "u16", 6)
            dev.add_point("holding", 2, "f32", 2.25, range=(-1.5, 8.5))
            dev.add_point("holding", 4, "s16", ramp={"from": -5, "to": 5, "step": 1}, range=(-10, 10))
            self.assertEqual([p.range for p in dev.points()], [(10, 90), None, (-1.5, 8.5), (-10, 10)])
            self.assertEqual([p.type for p in dev.points()],
                             [elk.ValueType.U16, elk.ValueType.U16, elk.ValueType.F32, elk.ValueType.S16])
            self.assertEqual(dev.get_value("holding-0"), 37)
            with self.assertRaisesRegex(ElkError, "outside"):
                dev.set_value("holding-0", 95)
            dev.set_value("holding-0", 90)
            self.assertEqual(dev.get_value("holding-0"), 90)
            with self.assertRaisesRegex(ElkError, "start value is outside"):
                dev.add_point("holding", 8, "u16", 95, range=(10, 90))
            with self.assertRaisesRegex(ElkError, "min <= max"):
                dev.add_point("holding", 8, "u16", 5, range=(10, 3))
            with self.assertRaisesRegex(ElkError, "numeric"):
                dev.add_point("coil", 0, "bool", False, range=(0, 1))
            with self.assertRaisesRegex(ElkError, "range is"):
                dev.add_point("holding", 8, "u16", 5, range=10)

    def test_read_only_points(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 5, access="read-only")
            dev.add_point("holding", 1, "u16", 6)
            dev.add_point("coil", 0, "bool", 1, access="read-only")
            dev.add_endpoint("ep")
            with self.assertRaisesRegex(ElkError, "refuse client writes"):
                dev.add_point("input", 0, "u16", 1, access="read-only")
            dev.write("holding", 0, 9)  # the host may write read-only points
            dev.set_value("holding-0", 10)
            self.assertEqual(dev.read("holding", 0, 1), [10])
            options = elk.EndpointOptions(link="tcp", port=0, name="ep")
            with ctx.serve(options).start() as endpoint:
                with socket.create_connection(("127.0.0.1", endpoint.port), timeout=2) as sock:
                    def write(fc, *words):
                        sock.sendall(struct.pack(">HHHBB%dH" % len(words), 1, 0, 2 + 2 * len(words), 1, fc, *words))
                        reply = sock.recv(256)
                        return reply[8] if reply[7] & 0x80 else None

                    self.assertEqual(write(6, 0, 1), 2)
                    self.assertEqual(write(6, 1, 77), None)
                    self.assertEqual(write(5, 0, 0), 2)
                    self.assertEqual(mbap_read(sock, 1, 0, 2), [10, 77])
                self.assertEqual(dev.read("coil", 0, 1), [1])

    def test_serve_config_text(self):
        with elk.serve(config_text=SERVED_DEVICES, port=0) as srv:
            self.assertGreater(srv.port, 0)
            with socket.create_connection(("127.0.0.1", srv.port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 7, 0), [42])
                srv.device(7).set_value("p0", 43)
                self.assertEqual(mbap_read(sock, 7, 0), [43])
            thread = srv.endpoint._thread
            with self.assertRaises(ElkError):
                srv.device(99)
        self.assertFalse(thread.is_alive())
        self.assertTrue(srv.context.closed)

    def test_serve_config_file_udp(self):
        with tempfile.TemporaryDirectory() as tmp:	# not NamedTemporaryFile: Windows cannot reopen an open one
            path = os.path.join(tmp, "devices.scm")
            with open(path, "w") as f:
                f.write(SERVED_DEVICES)
            with elk.serve(config=path, link="udp", port=0) as srv:
                self.assertTrue(elk.probe(EndpointOptions(link="udp", port=srv.port), 7))

    def test_serve_uses_config_endpoint_section(self):
        port = free_port(socket.SOCK_DGRAM)
        text = "(endpoint \"ep-11\" (link udp) (port %d))\n" % port + DEVICES
        with elk.serve(config_text=text) as srv:
            self.assertEqual(srv.port, port)
            self.assertTrue(elk.probe(EndpointOptions(link="udp", port=port), 7))
        with elk.serve(config_text=text, port=0) as srv:
            self.assertNotEqual(srv.port, port)
            self.assertGreater(srv.port, 0)
            self.assertTrue(elk.probe(EndpointOptions(link="udp", port=srv.port), 7))
        with elk.serve(config_text=text, link="tcp", port=0) as srv:  # override wins
            with socket.create_connection(("127.0.0.1", srv.port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 7, 0), [42])

    def test_serve_config_without_endpoint(self):
        # The binary only simulates such a config; the helper gives it an endpoint that serves every device.
        two = DEVICES + '(device "other" (id (modbus 8)) (point "q" (id (modbus (holding 0))) (static 5) (access read-only)))'
        with elk.serve(config_text=two, port=0) as srv:
            self.assertEqual(srv.context.running_endpoints[0].name, "default")
            with socket.create_connection(("127.0.0.1", srv.port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 7, 0), [42])
                self.assertEqual(mbap_read(sock, 8, 0), [5])
        with elk.serve(config_text=DEVICES, port=0, name="mine") as srv:
            self.assertEqual(srv.context.running_endpoints[0].name, "mine")
            with socket.create_connection(("127.0.0.1", srv.port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 7, 0), [42])

    def test_serve_errors(self):
        with self.assertRaisesRegex(ElkError, "config or config_text"):
            with elk.serve(name="ep"):  # no devices
                pass
        same_unit = DEVICES + '(device "twin" (id (modbus 7)) (point "q" (id (modbus (holding 0))) (static 5) (access read-only)))'
        with self.assertRaisesRegex(ElkError, "unit id 7"):
            with elk.serve(config_text=same_unit, port=0):
                pass
        with self.assertRaises(ElkError):
            with elk.serve(config_text="(device", ):
                pass


class AccessHookTest(unittest.TestCase):
    def raw_write(self, sock, unit, address, value):
        """FC 06; returns the echoed value or ("exception", code)."""
        sock.sendall(struct.pack(">HHHBBHH", 2, 0, 6, unit, 6, address, value))
        reply = sock.recv(256)
        if reply[7] & 0x80:
            return ("exception", reply[8])
        return struct.unpack(">H", reply[10:12])[0]

    def raw_write_multiple(self, sock, unit, address, values):
        """FC 16; returns (address, quantity) or ("exception", code)."""
        pdu = struct.pack(">BHHB", 16, address, len(values), 2 * len(values))
        pdu += struct.pack(">%dH" % len(values), *values)
        sock.sendall(struct.pack(">HHHB", 2, 0, len(pdu) + 1, unit) + pdu)
        reply = sock.recv(256)
        if reply[7] & 0x80:
            return ("exception", reply[8])
        return struct.unpack(">HH", reply[8:12])

    def test_hook_refreshes_values_and_calls_back_into_the_device(self):
        seen = []
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 1)
            dev.add_point("holding", 1, "u16", 2)
            dev.add_endpoint("ep")

            def hook(access):
                seen.append(access)
                if access.kind == elk.AccessKind.READ:
                    dev.set_value("holding-0", 500 + len(seen))  # reentrant: the lock is an RLock
                    dev.get_value("holding-1")

            dev.set_access_hook(hook)
            with ctx.serve(port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    self.assertEqual(mbap_read(sock, 1, 0, 2), [501, 2])
                    self.assertEqual(mbap_read(sock, 1, 0), [502])
                    self.assertEqual(seen[0].kind, elk.AccessKind.READ)
                    self.assertEqual(
                        (seen[0].space, seen[0].address, seen[0].count, seen[0].values, seen[0].function_code),
                        (elk.Space.HOLDING, 0, 2, None, 3))
                    self.assertEqual(self.raw_write(sock, 1, 1, 77), 77)
                    self.assertEqual(seen[-1].kind, elk.AccessKind.WRITE)
                    self.assertEqual((seen[-1].values, seen[-1].function_code), ([77], 6))
                    self.assertEqual(seen[0].protocol, elk.AccessProtocol.MODBUS)  # a Modbus request
                    dev.set_access_hook(None)
                    n = len(seen)
                    self.assertEqual(mbap_read(sock, 1, 0), [502])
                    self.assertEqual(len(seen), n)

    def test_written_hook_after_client_writes_only(self):
        seen = []
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 1)
            dev.add_point("holding", 1, "u16", 0)
            dev.add_endpoint("ep")
            mode = {"v": "ok"}

            def written(access):
                seen.append((access.kind, access.function_code, access.address, access.values))
                if mode["v"] == "raise":
                    raise RuntimeError("boom")
                dev.set_value("holding-1", access.values[0] + 1)  # reentrant host write, no recursion

            def veto(access):
                return 6 if access.kind == elk.AccessKind.WRITE and access.values[0] == 99 else None

            dev.set_written_hook(written)
            dev.set_access_hook(veto)
            with ctx.serve(port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    self.assertEqual(self.raw_write(sock, 1, 0, 7), 7)
                    self.assertEqual(seen, [(elk.AccessKind.WRITE, 6, 0, [7])])
                    self.assertEqual(dev.get_value("holding-1"), 8)
                    self.assertEqual(self.raw_write(sock, 1, 0, 99), ("exception", 6))
                    self.assertEqual(len(seen), 1)
                    dev.write("holding", 0, [5])  # host write: not reported
                    self.assertEqual(len(seen), 1)
                    mode["v"] = "raise"
                    self.assertEqual(self.raw_write(sock, 1, 0, 3), 3)  # raising hook: write stays
                    self.assertEqual(len(seen), 2)
                    dev.set_written_hook(None)
                    self.assertEqual(self.raw_write(sock, 1, 0, 4), 4)
                    self.assertEqual(len(seen), 2)

    def test_raising_hook_prints_and_the_request_succeeds(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)

            def boom(access):
                raise RuntimeError("boom")

            dev.add_point("holding", 0, "u16", 1, on_read=boom, on_write=boom)
            dev.add_endpoint("ep")
            with ctx.serve(port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    err = io.StringIO()
                    with contextlib.redirect_stderr(err):
                        self.assertEqual(mbap_read(sock, 1, 0), [1])
                        self.assertEqual(self.raw_write(sock, 1, 0, 9), 9)
                    self.assertIn("RuntimeError: boom", err.getvalue())
                    self.assertEqual(dev.read("holding", 0), [9])  # the write stays applied

    def test_config_action_and_callback_run_in_order(self):
        config = ('(endpoint "ep-9" (port 15031))'
                  '(device "dev-10" (id (modbus 1))'
                  '  (point "counter" (id (modbus (holding 0))) (static 0) (on-read (set! self (+ self 100))) (access read-only)))')
        with elk.serve(config_text=config, port=0) as srv:
            dev = srv.device(1)
            seen = []

            def hook(access):
                # Runs before the point's (on-read ...) action: the value is not updated yet.
                seen.append(dev.get_value("counter"))

            from elk import _lib
            fn = dev._point_callback(hook)  # attach to the config-defined point through the C API
            self.assertEqual(dev._set_hook(b"counter", _lib.HOOK_BEFORE_READ, fn), 0)
            with socket.create_connection(("127.0.0.1", srv.port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 1, 0), [100])
                self.assertEqual(mbap_read(sock, 1, 0), [200])
            self.assertEqual(seen, [0, 100])  # callback first, then the action

    def test_point_callbacks_attach_to_a_config_device(self):
        config = ('(endpoint "ep-9" (port 15031))'
                  '(device "dev-11" (id (modbus 1))'
                  '  (point "h0" (id (modbus (holding 0))) (static 1))'
                  '  (point "i10" (id (modbus (input 10))) (static 5)))')
        with elk.serve(config_text=config, port=0) as srv:
            dev = srv.device(1)
            seen = []
            # The point comes from the config file; the callback is attached afterwards.
            dev.point_on_read("i10", lambda access: seen.append(("read", dev.get_value("i10"))))
            dev.point_on_write("h0", lambda access: seen.append(("write", dev.read("holding", 0))))
            with socket.create_connection(("127.0.0.1", srv.port), timeout=2) as sock:
                self.assertEqual(mbap_read(sock, 1, 10, fc=4), [5])
                self.assertEqual(self.raw_write(sock, 1, 0, 7), 7)
            self.assertEqual(seen, [("read", 5.0), ("write", [7])])

    def test_point_callback_replace_and_clear(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 1)
            dev.add_endpoint("ep")
            seen = []
            dev.point_on_write("holding-0", lambda access: seen.append("first"))
            dev.point_on_write("holding-0", lambda access: seen.append("second"))  # replaces
            with ctx.serve(port=0, name="ep").start() as endpoint:
                with socket.create_connection(("127.0.0.1", endpoint.port), timeout=2) as sock:
                    self.assertEqual(self.raw_write(sock, 1, 0, 2), 2)
                    self.assertEqual(seen, ["second"])
                    seen.clear()
                    dev.point_on_write("holding-0", None)  # clears
                    self.assertEqual(self.raw_write(sock, 1, 0, 3), 3)
                    self.assertEqual(seen, [])

    def test_point_callback_replace_and_clear_release_the_old_callbacks(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 1)
            for _ in range(100):
                dev.point_on_read("holding-0", lambda access: None)
                dev.point_on_read("holding-0", lambda access: None)  # replaces
                dev.point_on_write("holding-0", lambda access: None)
                dev.point_on_read("holding-0", None)
                dev.point_on_write("holding-0", None)
            self.assertEqual(len(dev._point_cb_refs), 0)
            dev.point_on_read("holding-0", lambda access: None)
            self.assertEqual(len(dev._point_cb_refs), 1)

    def test_unmapped_points_are_reached_by_name(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("scratch", type="f32", value=1.5)
            dev.add_point("mapped", modbus=("holding", 4), value=9)
            self.assertEqual(dev.get_value("scratch"), 1.5)
            dev.set_value("scratch", -7.25)
            self.assertEqual(dev.get_value("scratch"), -7.25)
            dev.set_value("mapped", 12)
            self.assertEqual(dev.get_value("mapped"), 12)
            with self.assertRaises(ElkError):
                dev.get_value("nosuch")
            with self.assertRaises(ElkError):  # no client can reach an unmapped point
                dev.add_point("hooked", on_read=lambda access: None)

    def test_point_callback_errors(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 1)
            with self.assertRaises(ElkError):  # no point starts there
                dev.point_on_read("holding-5", lambda access: None)
            with self.assertRaises(ElkError):
                dev.point_on_write("holding-0", "not callable")

    def test_range_access_calls_each_point_once_in_address_order(self):
        seen = []
        with elk.Context() as ctx:
            dev = ctx.add_device(1)

            def cb(name):
                return lambda access: seen.append((name, "read" if access.kind == elk.AccessKind.READ
                                                   else "write"))

            dev.add_point("holding", 0, "u16", 1, on_read=cb("0"), on_write=cb("0"))
            dev.add_point("holding", 1, "u32", 0x00020003, on_read=cb("1"), on_write=cb("1"))
            dev.add_point("holding", 3, "u16", 4, on_read=cb("3"), on_write=cb("3"))
            dev.add_point("holding", 4, "u16", 5)  # no callback
            dev.add_endpoint("ep")
            with ctx.serve(port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    self.assertEqual(mbap_read(sock, 1, 0, 5), [1, 2, 3, 4, 5])
                    self.assertEqual(seen, [("0", "read"), ("1", "read"), ("3", "read")])
                    seen.clear()
                    self.assertEqual(self.raw_write_multiple(sock, 1, 0, [7, 8, 9, 10, 11]), (0, 5))
                    self.assertEqual(seen, [("0", "write"), ("1", "write"), ("3", "write")])


    def test_frame_hook_sees_rewrites_and_drops_frames(self):
        seen = []
        rule = {"rx": None, "tx": None}
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 0x1111)
            dev.add_point("holding", 1, "u16", 0x2222)
            dev.add_endpoint("ep")

            def hook(frame):
                seen.append(frame)
                action = rule["rx" if frame.direction == elk.FrameDirection.RECEIVED else "tx"]
                return action(frame) if action else None

            with ctx.serve(port=0, name="ep") as endpoint:
                port = endpoint.port
                endpoint.start()
                endpoint.set_frame_hook(hook)
                with socket.create_connection(("127.0.0.1", port), timeout=0.5) as sock:
                    self.assertEqual(mbap_read(sock, 1, 0), [0x1111])
                    rx, tx = seen
                    self.assertEqual((rx.direction, tx.direction), (elk.FrameDirection.RECEIVED,
                                                                    elk.FrameDirection.SENT))
                    self.assertEqual((rx.link, rx.framing, rx.capacity), (elk.Link.TCP, elk.Framing.MBAP, 260))
                    self.assertTrue(rx.peer.startswith("127.0.0.1:"))
                    self.assertEqual(rx.data[7:], bytes([3, 0, 0, 0, 1]))
                    self.assertEqual(tx.data[7:], bytes([3, 2, 0x11, 0x11]))

                    rule["rx"] = lambda f: f.data[:9] + b"\x01" + f.data[10:]  # read address 1 instead
                    self.assertEqual(mbap_read(sock, 1, 0), [0x2222])
                    rule["rx"] = None
                    rule["tx"] = lambda f: f.data[:-1] + b"\x99"
                    self.assertEqual(mbap_read(sock, 1, 0), [0x1199])

                    # b"" drops, so does a replacement longer than the capacity; the connection survives.
                    for kind, action in (("rx", lambda f: b""), ("tx", lambda f: b""),
                                         ("rx", lambda f: bytes(f.capacity + 1)),
                                         ("tx", lambda f: bytes(f.capacity + 1))):
                        rule["rx"] = rule["tx"] = None
                        rule[kind] = action
                        with self.assertRaises(socket.timeout):
                            mbap_read(sock, 1, 0)
                    rule["rx"] = rule["tx"] = None

                    # A raising hook lets the frame through.
                    def boom(frame):
                        raise RuntimeError("boom")

                    rule["rx"] = boom
                    with contextlib.redirect_stderr(io.StringIO()):
                        self.assertEqual(mbap_read(sock, 1, 0), [0x1111])
                    rule["rx"] = None

                    endpoint.set_frame_hook(None)
                    n = len(seen)
                    self.assertEqual(mbap_read(sock, 1, 0), [0x1111])
                    self.assertEqual(len(seen), n)

    def test_connection_hook_reports_open_and_close(self):
        seen = []
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 0x1111)
            dev.add_endpoint("ep")
            with ctx.serve(port=0, name="ep") as endpoint:
                port = endpoint.port
                endpoint.start()
                endpoint.set_connection_hook(seen.append)
                with socket.create_connection(("127.0.0.1", port), timeout=0.5) as sock:
                    self.assertEqual(mbap_read(sock, 1, 0), [0x1111])
                    local = sock.getsockname()
                deadline = time.time() + 2
                while len(seen) < 2 and time.time() < deadline:
                    time.sleep(0.01)
                opened, closed = seen
                self.assertTrue(opened.connected)
                self.assertEqual((opened.link, opened.reason), (elk.Link.TCP, elk.CloseReason.NONE))
                self.assertEqual(opened.peer, f"127.0.0.1:{local[1]}")
                self.assertFalse(closed.connected)
                self.assertEqual((closed.id, closed.peer), (opened.id, opened.peer))
                self.assertEqual(closed.reason, elk.CloseReason.PEER)

                # A client still connected when the endpoint is closed gets a ENDPOINT_STOP close.
                with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                    deadline = time.time() + 2
                    while len(seen) < 3 and time.time() < deadline:
                        time.sleep(0.01)
                    self.assertEqual(len(seen), 3)
                    self.assertNotEqual(seen[2].id, opened.id)
                    endpoint.close()
                self.assertEqual(len(seen), 4)
                self.assertEqual((seen[3].id, seen[3].reason), (seen[2].id, elk.CloseReason.ENDPOINT_STOP))

    def test_connection_hook_exception_is_printed(self):
        with elk.Context() as ctx:
            ctx.add_device(1).add_endpoint("ep")
            with ctx.serve(port=0, name="ep") as endpoint:
                port = endpoint.port
                endpoint.start()

                def boom(_event):
                    raise RuntimeError("boom")

                endpoint.set_connection_hook(boom)
                err = io.StringIO()
                with contextlib.redirect_stderr(err):
                    with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                        deadline = time.time() + 2
                        while "boom" not in err.getvalue() and time.time() < deadline:
                            time.sleep(0.01)
                self.assertIn("RuntimeError: boom", err.getvalue())
                endpoint.set_connection_hook(None)

    def test_hook_veto_and_raising_hook(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", 1)
            dev.add_endpoint("ep")
            mode = {"v": "veto"}

            def hook(access):
                if mode["v"] == "raise":
                    raise RuntimeError("boom")
                return 6 if access.kind == elk.AccessKind.WRITE else None

            dev.set_access_hook(hook)
            with ctx.serve(port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    self.assertEqual(self.raw_write(sock, 1, 0, 9), ("exception", 6))
                    self.assertEqual(dev.read("holding", 0), [1])
                    mode["v"] = "raise"
                    with contextlib.redirect_stderr(io.StringIO()):
                        self.assertEqual(mbap_read(sock, 1, 0), ("exception", 4))
                        self.assertEqual(self.raw_write(sock, 1, 0, 9), ("exception", 4))
                    self.assertEqual(dev.read("holding", 0), [1])


def mbap_pdu(sock, unit, pdu):
    """Sends one PDU over MBAP and returns the response PDU."""
    sock.sendall(struct.pack(">HHHB", 1, 0, len(pdu) + 1, unit) + pdu)
    reply = b""
    while len(reply) < 8:
        chunk = sock.recv(512)
        if not chunk:
            raise EOFError("connection closed")
        reply += chunk
    length = struct.unpack(">H", reply[4:6])[0]
    while len(reply) < 6 + length:
        reply += sock.recv(512)
    return reply[7:6 + length]


class FunctionTest(unittest.TestCase):
    def test_reply_exception_silence_and_errors(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, "u16", value=7)

            def status(call):
                request = call.modbus.data
                self.assertEqual((call.kind, call.function, call.modbus.function_code),
                                 (elk.CallKind.MODBUS, "status", 0x41))
                if request == b"\x00":
                    return None
                if request == b"\x01":
                    return 6
                if request == b"\x02":
                    raise RuntimeError("boom")
                if request == b"\x03":
                    return b"x" * 253
                return bytes(reversed(request)) + bytes([int(dev.get_value("holding-0"))])  # reentrant

            dev.add_function("status", status, modbus=0x41)
            self.assertEqual(dev.info().functions, [elk.FunctionInfo("status", 0x41)])
            with self.assertRaises(elk.ElkError):
                dev.add_function("other", status, modbus=0x41)  # code used
            with self.assertRaises(elk.ElkError):
                dev.add_function("status", status, modbus=0x42)  # name used
            with self.assertRaises(elk.ElkError):
                dev.add_function("builtin", status, modbus=0x03)
            with self.assertRaises(elk.ElkError):
                dev.add_function("none", status)  # needs a Modbus code
            with self.assertRaises(elk.ElkError):
                dev.add_function("Bad Name", status, modbus=0x43)
            dev.add_endpoint("ep")
            with ctx.serve(port=0, name="ep").start() as endpoint:
                port = endpoint.port
                with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                    self.assertEqual(mbap_pdu(sock, 1, bytes([0x41, 1, 2])), bytes([0x41, 2, 1, 7]))
                    self.assertEqual(mbap_pdu(sock, 1, bytes([0x41, 1])), bytes([0xC1, 6]))
                    with contextlib.redirect_stderr(io.StringIO()):
                        self.assertEqual(mbap_pdu(sock, 1, bytes([0x41, 2])), bytes([0xC1, 4]))
                        self.assertEqual(mbap_pdu(sock, 1, bytes([0x41, 3])), bytes([0xC1, 4]))
                    sock.settimeout(0.3)
                    with self.assertRaises(socket.timeout):
                        mbap_pdu(sock, 1, bytes([0x41, 0]))   # no response


class AccessTargetsTest(unittest.TestCase):
    """The host API and the access hook for file records, FIFO queues and CANopen objects."""

    def device(self, ctx):
        dev = ctx.add_device(1)
        dev.add_file_record(1, 0, [10, 20, 30])
        dev.add_file_record(2, 5, [40])
        dev.add_fifo(0x100, [1, 2, 3])
        dev.add_canopen_object(5, 0x6041, 0, b"\x01\x02\x03\x04")
        dev.add_endpoint("ep")
        return dev

    def test_host_functions(self):
        with elk.Context() as ctx:
            dev = self.device(ctx)
            self.assertEqual(dev.read_file_records(1, 1, 2), [20, 30])
            dev.write_file_records(1, 0, [7, 8])
            dev.write_file_records(2, 5, 9)
            self.assertEqual(dev.read_file_records(1, 0, 3), [7, 8, 30])
            self.assertEqual(dev.read_file_records(2, 5), [9])
            with self.assertRaises(ElkError):
                dev.write_file_records(1, 2, [1, 2])  # record 3 is undefined
            self.assertEqual(dev.read_file_records(1, 2), [30])
            with self.assertRaises(ElkError):
                dev.add_file_record(1, 2, [5])  # overlaps
            dev.set_fifo(0x100, [5, 6])
            dev.set_fifo(0x100)
            with self.assertRaises(ElkError):
                dev.set_fifo(0x101, [1])
            with self.assertRaises(ElkError):
                dev.set_fifo(0x100, range(32))
            with self.assertRaises(ElkError):
                dev.add_fifo(0x100)
            dev.write_canopen(5, 0x6041, 0, b"\xAA\xBB", offset=1)
            self.assertEqual(dev.read_canopen(5, 0x6041, 0, 4), b"\x01\xAA\xBB\x04")
            with self.assertRaises(ElkError):
                dev.write_canopen(5, 0x6041, 0, b"\x00\x00", offset=3)
            with self.assertRaises(ElkError):
                dev.read_canopen(5, 0x6041, 1, 1)
            with self.assertRaises(ElkError):
                dev.add_canopen_object(5, 0x6041, 0, b"\x00")

    def serve_and_run(self, ctx, fn):
        with ctx.serve(port=0, name="ep").start() as endpoint:
            port = endpoint.port
            with socket.create_connection(("127.0.0.1", port), timeout=2) as sock:
                fn(sock)

    def test_file_record_hook(self):
        seen = []
        with elk.Context() as ctx:
            dev = self.device(ctx)

            def hook(access):
                seen.append(access)
                if access.target != elk.AccessTarget.FILE_RECORD:
                    return None
                if access.kind == elk.AccessKind.READ:
                    dev.write_file_records(access.file, access.address, 99)  # refresh
                elif access.address == 1:
                    return 6  # veto the second sub-request

            dev.set_access_hook(hook)

            def run(sock):
                read = bytes([0x14, 14, 6, 0, 1, 0, 1, 0, 1, 6, 0, 2, 0, 5, 0, 1])
                self.assertEqual(mbap_pdu(sock, 1, read),
                                 bytes([0x14, 8, 3, 6, 0, 99, 3, 6, 0, 99]))
                self.assertEqual([(a.kind, a.file, a.address, a.count, a.values) for a in seen],
                                 [(elk.AccessKind.READ, 1, 1, 1, None),
                                  (elk.AccessKind.READ, 2, 5, 1, None)])
                seen.clear()
                write = bytes([0x15, 18, 6, 0, 1, 0, 0, 0, 1, 0, 77, 6, 0, 1, 0, 1, 0, 1, 0, 88])
                self.assertEqual(mbap_pdu(sock, 1, write), bytes([0x95, 6]))
                self.assertEqual([(a.address, a.values) for a in seen], [(0, [77]), (1, [88])])
                self.assertEqual(dev.read_file_records(1, 0), [10])  # nothing written
            self.serve_and_run(ctx, run)

    def test_fifo_hook(self):
        with elk.Context() as ctx:
            dev = self.device(ctx)
            seen = []

            def hook(access):
                seen.append(access)
                if access.target == elk.AccessTarget.FIFO:
                    dev.set_fifo(access.address, [7, 8])

            dev.set_access_hook(hook)

            def run(sock):
                self.assertEqual(mbap_pdu(sock, 1, bytes([0x18, 1, 0])),
                                 bytes([0x18, 0, 6, 0, 2, 0, 7, 0, 8]))
                self.assertEqual((seen[0].target, seen[0].address, seen[0].function_code),
                                 (elk.AccessTarget.FIFO, 0x100, 0x18))
            self.serve_and_run(ctx, run)

    def test_canopen_hook(self):
        with elk.Context() as ctx:
            dev = self.device(ctx)
            seen = []
            veto = {"on": False}

            def hook(access):
                seen.append(access)
                if access.target != elk.AccessTarget.CANOPEN:
                    return None
                if access.kind == elk.AccessKind.READ:
                    dev.write_canopen(access.node, access.index, access.subindex, b"\xAB")
                elif veto["on"]:
                    return 2

            dev.set_access_hook(hook)

            def run(sock):
                read = bytes([0x2B, 0x0D, 0, 0, 5, 0x60, 0x41, 0, 0, 0, 0, 2])
                self.assertEqual(mbap_pdu(sock, 1, read), read + b"\xAB\x02")
                a = seen[0]
                self.assertEqual((a.target, a.kind, a.node, a.index, a.subindex, a.address, a.count, a.data),
                                 (elk.AccessTarget.CANOPEN, elk.AccessKind.READ, 5, 0x6041, 0, 0, 2, None))
                write = bytes([0x2B, 0x0D, 1, 0, 5, 0x60, 0x41, 0, 0, 2, 0, 2, 0x11, 0x22])
                veto["on"] = True
                self.assertEqual(mbap_pdu(sock, 1, write),
                                 bytes([0xAB, 0xFF, 0x00, 0x06, 0x0D, 0xCE, 0x20, 0x00, 0x00, 0x08]))
                self.assertEqual((seen[-1].kind, seen[-1].address, seen[-1].data),
                                 (elk.AccessKind.WRITE, 2, b"\x11\x22"))
                self.assertEqual(dev.read_canopen(5, 0x6041, 0, 4), b"\xAB\x02\x03\x04")
                veto["on"] = False
                self.assertEqual(mbap_pdu(sock, 1, write)[:2], bytes([0x2B, 0x0D]))
                self.assertEqual(dev.read_canopen(5, 0x6041, 0, 4), b"\xAB\x02\x11\x22")
            self.serve_and_run(ctx, run)

    def test_file_record_roundtrip(self):
        with elk.Context() as ctx:
            dev = self.device(ctx)

            def run(sock):
                read = bytes([0x14, 14, 6, 0, 1, 0, 1, 0, 1, 6, 0, 2, 0, 5, 0, 1])
                self.assertEqual(mbap_pdu(sock, 1, read),
                                 bytes([0x14, 8, 3, 6, 0, 20, 3, 6, 0, 40]))
                write = bytes([0x15, 18, 6, 0, 1, 0, 0, 0, 1, 0, 77, 6, 0, 1, 0, 1, 0, 1, 0, 88])
                self.assertEqual(mbap_pdu(sock, 1, write), write)  # the reply echoes the request
                self.assertEqual(dev.read_file_records(1, 0), [77])  # nothing else was written
                self.assertEqual(dev.read_file_records(1, 1), [88])
                self.assertEqual(dev.read_file_records(2, 5), [40])
            self.serve_and_run(ctx, run)

    def test_fifo_roundtrip(self):
        with elk.Context() as ctx:
            dev = self.device(ctx)

            def run(sock):
                self.assertEqual(mbap_pdu(sock, 1, bytes([0x18, 1, 0])),
                                 bytes([0x18, 0, 8, 0, 3, 0, 1, 0, 2, 0, 3]))
            self.serve_and_run(ctx, run)

    def test_remove_file_record_fifo_canopen_object_and_function(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_file_record(3, 10, [1, 2, 3])
            dev.add_file_record(3, 20, [4])
            dev.remove_file_record(3, 10)
            with self.assertRaises(ElkError):
                dev.read_file_records(3, 10)
            self.assertEqual(dev.read_file_records(3, 20), [4])
            with self.assertRaises(ElkError):
                dev.remove_file_record(3, 10)
            dev.remove_file_record(3, 20)
            dev.add_file_record(3, 10, [1, 2, 3])  # free again
            dev.add_fifo(7, [1])
            dev.remove_fifo(7)
            with self.assertRaises(ElkError):
                dev.remove_fifo(7)
            dev.add_fifo(7)
            dev.add_canopen_object(5, 0x6041, 1, b"\x01\x02")
            dev.remove_canopen_object(5, 0x6041, 1)
            with self.assertRaises(ElkError):
                dev.read_canopen(5, 0x6041, 1, 1)
            with self.assertRaises(ElkError):
                dev.remove_canopen_object(5, 0x6041, 1)
            dev.add_function("status", lambda call: b"", modbus=0x41)
            dev.remove_function("status")
            self.assertEqual(dev.info().functions, [])
            with self.assertRaises(ElkError):
                dev.remove_function("status")
            dev.add_function("status", lambda call: b"", modbus=0x41)  # name and code are free again

    def test_remove_point(self):
        with elk.Context() as ctx:
            dev = ctx.add_device(1)
            dev.add_point("holding", 0, name="a", value=1)
            dev.add_point("holding", 1, name="b", value=2)
            dev.add_point("holding", 2, name="c", value=3)
            dev.remove_point("b")
            self.assertEqual(dev.get_value("a"), 1)
            self.assertEqual(dev.get_value("c"), 3)
            with self.assertRaises(ElkError):
                dev.get_value("b")
            with self.assertRaises(ElkError):
                dev.remove_point("b")
            dev.add_point("holding", 1, name="b", value=9)  # the address and the name are free again
            self.assertEqual(dev.get_value("b"), 9)

    def test_canopen_roundtrip(self):
        with elk.Context() as ctx:
            dev = self.device(ctx)

            def run(sock):
                read = bytes([0x2B, 0x0D, 0, 0, 5, 0x60, 0x41, 0, 0, 0, 0, 2])
                self.assertEqual(mbap_pdu(sock, 1, read), read + b"\x01\x02")
                write = bytes([0x2B, 0x0D, 1, 0, 5, 0x60, 0x41, 0, 0, 2, 0, 2, 0x11, 0x22])
                self.assertEqual(mbap_pdu(sock, 1, write),
                                 bytes([0x2B, 0x0D, 1, 0, 5, 0x60, 0x41, 0, 0, 2, 0, 0]))
                self.assertEqual(dev.read_canopen(5, 0x6041, 0, 4), b"\x01\x02\x11\x22")
            self.serve_and_run(ctx, run)


class LockTest(unittest.TestCase):
    def test_concurrent_access_while_serving(self):
        with elk.serve(config_text=SERVED_DEVICES, port=0) as srv:
            dev = srv.device(7)
            errors = []

            def worker():
                try:
                    for i in range(200):
                        dev.set_value("p0", i)
                        dev.get_value("p0")
                except Exception as exc:  # pragma: no cover
                    errors.append(exc)

            threads = [threading.Thread(target=worker) for _ in range(3)]
            with socket.create_connection(("127.0.0.1", srv.port), timeout=2) as sock:
                for t in threads:
                    t.start()
                for _ in range(50):
                    self.assertEqual(len(mbap_read(sock, 7, 0)), 1)
            for t in threads:
                t.join(10)
                self.assertFalse(t.is_alive())
            self.assertEqual(errors, [])


if __name__ == "__main__":
    unittest.main()
