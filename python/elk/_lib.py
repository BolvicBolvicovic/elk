"""Finds and loads libelk.so (libelk.dylib on macOS, elk.dll on Windows) and declares its C signatures."""
import ctypes
import ctypes.util
import os
import sys
from pathlib import Path

VERSION = "0.0.1"


PROTOCOL_NONE, PROTOCOL_MODBUS, PROTOCOL_MQTT, PROTOCOL_COUNT = 0, 1, 2, 3  # elk_protocol_t
IDS_REPLACE, IDS_MERGE = 0, 1  # elk_ids_merge_t


class IdC(ctypes.Structure):
    """@brief elk_id_t: the id of a device or a point in one protocol; protocol 0 is no id."""

    _fields_ = [("protocol", ctypes.c_int), ("space", ctypes.c_int), ("address", ctypes.c_uint32),
                ("mqtt", ctypes.c_char_p)]


class FunctionIdsC(ctypes.Structure):
    _fields_ = [("modbus", ctypes.c_uint8), ("mqtt", ctypes.c_char_p)]


class _InfoFunction(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("id", FunctionIdsC)]


class ModbusGatewayC(ctypes.Structure):
    _fields_ = [("remote", ctypes.c_char_p), ("unit", ctypes.c_uint8)]


class ModbusDeviceInfoC(ctypes.Structure):
    _fields_ = [("any_unit", ctypes.c_bool), ("gateway", ModbusGatewayC)]


class DeviceInfoC(ctypes.Structure):
    _fields_ = [
        ("name", ctypes.c_char_p),
        ("ids", IdC * PROTOCOL_COUNT),
        ("point_count", ctypes.c_uint32 * 4),
        ("function_count", ctypes.c_uint32),
        ("functions", _InfoFunction * 8),
        ("modbus", ModbusDeviceInfoC),
    ]


class _Ramp(ctypes.Structure):
    _fields_ = [
        ("from_", ctypes.c_double),
        ("to", ctypes.c_double),
        ("step", ctypes.c_double),
        ("every_ms", ctypes.c_uint32),
        ("mode", ctypes.c_int),
    ]


class _Sine(ctypes.Structure):
    _fields_ = [
        ("offset", ctypes.c_double),
        ("amplitude", ctypes.c_double),
        ("period_ms", ctypes.c_uint32),
        ("phase_deg", ctypes.c_double),
    ]


class _Lag(ctypes.Structure):
    _fields_ = [
        ("target_point", ctypes.c_char_p),
        ("target", ctypes.c_double),
        ("tau_ms", ctypes.c_uint32),
        ("has_initial", ctypes.c_bool),
        ("initial", ctypes.c_double),
        ("gain", ctypes.c_double),
        ("offset", ctypes.c_double),
    ]


class _Noise(ctypes.Structure):
    _fields_ = [
        ("amplitude", ctypes.c_double),
        ("every_ms", ctypes.c_uint32),
        ("gaussian", ctypes.c_bool),
    ]


class _Degradation(ctypes.Structure):
    _fields_ = [
        ("after_ms", ctypes.c_uint32),
        ("drift_per_hour", ctypes.c_double),
        ("noise_growth_per_hour", ctypes.c_double),
        ("has_stuck", ctypes.c_bool),
        ("stuck_after_ms", ctypes.c_uint32),
        ("has_fail", ctypes.c_bool),
        ("fail_after_ms", ctypes.c_uint32),
    ]


class _FaultStep(ctypes.Structure):
    _fields_ = [("after_ms", ctypes.c_uint32), ("count", ctypes.c_uint32)]


class FaultOwnerC(ctypes.Structure):
    _fields_ = [("kind", ctypes.c_int), ("name", ctypes.c_char_p)]


class FaultC(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_int),
        ("percent", ctypes.c_uint32),
        ("delay_ms", ctypes.c_uint32),
        ("down_ms", ctypes.c_uint32),
        ("modbus_exception", ctypes.c_uint8),
        ("schedule_count", ctypes.c_uint32),
        ("schedule", _FaultStep * 8),
    ]


class _AccessTableC(ctypes.Structure):
    _fields_ = [("space", ctypes.c_int), ("address", ctypes.c_uint32), ("count", ctypes.c_uint32),
                ("values", ctypes.POINTER(ctypes.c_uint16))]


class _AccessFileRecordC(ctypes.Structure):
    _fields_ = [("file", ctypes.c_uint16), ("record", ctypes.c_uint32), ("count", ctypes.c_uint32),
                ("values", ctypes.POINTER(ctypes.c_uint16))]


class _AccessFifoC(ctypes.Structure):
    _fields_ = [("address", ctypes.c_uint32)]


class _AccessCanopenC(ctypes.Structure):
    _fields_ = [("node", ctypes.c_uint8), ("index", ctypes.c_uint16), ("subindex", ctypes.c_uint8),
                ("offset", ctypes.c_uint32), ("count", ctypes.c_uint32),
                ("data", ctypes.POINTER(ctypes.c_uint8)), ("data_size", ctypes.c_uint32)]


class _AccessPayloadC(ctypes.Union):
    _fields_ = [("table", _AccessTableC), ("file_record", _AccessFileRecordC), ("fifo", _AccessFifoC),
                ("canopen", _AccessCanopenC)]


class AccessC(ctypes.Structure):
    _fields_ = [("kind", ctypes.c_int), ("target", ctypes.c_int), ("function_code", ctypes.c_uint8),
                ("protocol", ctypes.c_int), ("payload", _AccessPayloadC)]


HOOK_FN = ctypes.CFUNCTYPE(ctypes.c_uint8, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                           ctypes.POINTER(AccessC))


def _limits(ctype):
    """@brief A struct of min, max and start, the members of the `range` union of elk_point_t."""

    class Limits(ctypes.Structure):
        _fields_ = [("min", ctype), ("max", ctype), ("start", ctype)]

    return Limits


class _PointRange(ctypes.Union):
    """@brief elk_range_t, the `range` of elk_point_t: the limits and start value, by type."""

    _fields_ = [("as_u64", _limits(ctypes.c_uint64)), ("as_s64", _limits(ctypes.c_int64)),
                ("as_f64", _limits(ctypes.c_double)), ("as_u32", _limits(ctypes.c_uint32)),
                ("as_s32", _limits(ctypes.c_int32)), ("as_f32", _limits(ctypes.c_float)),
                ("as_u16", _limits(ctypes.c_uint16)), ("as_s16", _limits(ctypes.c_int16))]


class _PointValue(ctypes.Union):
    """@brief elk_scalar_t, the `value` of elk_point_t and of elk_value_t: the member that matches the type."""

    _fields_ = [("as_u64", ctypes.c_uint64), ("as_s64", ctypes.c_int64), ("as_f64", ctypes.c_double),
                ("as_u32", ctypes.c_uint32), ("as_s32", ctypes.c_int32), ("as_f32", ctypes.c_float),
                ("as_u16", ctypes.c_uint16), ("as_s16", ctypes.c_int16), ("as_bool", ctypes.c_bool)]


class TargetC(ctypes.Structure):
    _fields_ = [
        ("ids", IdC * PROTOCOL_COUNT),
        ("device", IdC),
        ("type", ctypes.c_int),
        ("word_order", ctypes.c_int),
        ("byte_order", ctypes.c_int),
        ("length", ctypes.c_uint32),
        ("count", ctypes.c_uint32),
    ]


class _PointValueOrRange(ctypes.Union):
    _fields_ = [("value", _PointValue), ("range", _PointRange)]


class _PointClock(ctypes.Structure):
    _fields_ = [("field", ctypes.c_int), ("utc", ctypes.c_bool)]


class _PointParams(ctypes.Union):
    _fields_ = [("ramp", _Ramp), ("sine", _Sine), ("lag", _Lag), ("clock", _PointClock)]


class PointC(ctypes.Structure):
    _anonymous_ = ("_u", "_p")
    _fields_ = [
        ("ids", IdC * PROTOCOL_COUNT),
        ("type", ctypes.c_int),
        ("word_order", ctypes.c_int),
        ("kind", ctypes.c_int),
        ("ranged", ctypes.c_bool),
        ("_u", _PointValueOrRange),
        ("byte_order", ctypes.c_int),
        ("length", ctypes.c_uint32),
        ("text", ctypes.c_char_p),
        ("access", ctypes.c_int),
        ("note", ctypes.c_char_p),
        ("unit", ctypes.c_char_p),
        ("_p", _PointParams),
        ("noise", _Noise),
        ("degradation", _Degradation),
        ("on_read", HOOK_FN),
        ("on_read_user", ctypes.c_void_p),
        ("on_write", HOOK_FN),
        ("on_write_user", ctypes.c_void_p),
        ("name", ctypes.c_char_p),
    ]


RTS_FN = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_bool)


class Rs485OptionsC(ctypes.Structure):
    _fields_ = [
        ("mode", ctypes.c_int),
        ("rts_active_low", ctypes.c_bool),
        ("rts_delay_before_us", ctypes.c_uint32),
        ("rts_delay_after_us", ctypes.c_uint32),
        ("set_rts", RTS_FN),
        ("set_rts_user", ctypes.c_void_p),
    ]


class ModbusEndpointOptionsC(ctypes.Structure):
    _fields_ = [
        ("baud", ctypes.c_uint32),
        ("frame_gap_ms", ctypes.c_uint32),
        ("strict_t15", ctypes.c_bool),
        ("broadcast_execute", ctypes.c_bool),
        ("char_timing", ctypes.c_bool),
    ]


class TlsOptionsC(ctypes.Structure):
    """@brief elk_tls_options_t: the TLS settings of an endpoint or of a client."""

    _fields_ = [
        ("enabled", ctypes.c_bool),
        ("certificate", ctypes.c_char_p),
        ("private_key", ctypes.c_char_p),
        ("ca_certificate", ctypes.c_char_p),
        ("optional_client_certificate", ctypes.c_bool),
        ("min_version", ctypes.c_int),
        ("ciphers_1_2", ctypes.c_char_p),
        ("ciphersuites_1_3", ctypes.c_char_p),
        ("handshake_timeout_ms", ctypes.c_uint32),
        ("server_name", ctypes.c_char_p),
        ("insecure", ctypes.c_bool),
    ]


class TcpOptionsC(ctypes.Structure):
    """@brief elk_tcp_options_t: the TCP link."""

    _fields_ = [
        ("address", ctypes.c_char_p),
        ("port", ctypes.c_uint16),
        ("any_port", ctypes.c_bool),
        ("idle_timeout_ms", ctypes.c_uint32),
        ("tls", TlsOptionsC),
    ]


class UdpOptionsC(ctypes.Structure):
    """@brief elk_udp_options_t: the UDP link."""

    _fields_ = [
        ("address", ctypes.c_char_p),
        ("port", ctypes.c_uint16),
        ("any_port", ctypes.c_bool),
    ]


class SerialOptionsC(ctypes.Structure):
    """@brief elk_serial_options_t: a serial line or the PTY of an endpoint."""

    _fields_ = [
        ("path", ctypes.c_char_p),
        ("baud", ctypes.c_uint32),
        ("data_bits", ctypes.c_uint32),
        ("parity", ctypes.c_int),
        ("stop_bits", ctypes.c_uint32),
        ("rs485", Rs485OptionsC),
    ]


class FdOptionsC(ctypes.Structure):
    """@brief elk_fd_options_t: a byte-stream fd of the host."""

    _fields_ = [("fd", ctypes.c_int)]


class _LinkMembersC(ctypes.Union):
    _fields_ = [("tcp", TcpOptionsC), ("udp", UdpOptionsC), ("serial", SerialOptionsC), ("fd", FdOptionsC)]


class LinkOptionsC(ctypes.Structure):
    """@brief elk_link_options_t: a link kind and the settings of that kind (the members share their storage)."""

    _anonymous_ = ("u",)
    _fields_ = [("kind", ctypes.c_int), ("u", _LinkMembersC)]


class MqttOptionsC(ctypes.Structure):
    """@brief elk_mqtt_options_t."""

    _fields_ = [
        ("retain", ctypes.c_bool),
        ("username", ctypes.c_char_p),
        ("password", ctypes.c_char_p),
        ("client_id", ctypes.c_char_p),
        ("will_topic", ctypes.c_char_p),
        ("will_message", ctypes.c_char_p),
        ("will_retain", ctypes.c_bool),
        ("qos", ctypes.c_uint8),
        ("websocket", ctypes.c_bool),
        ("subscribe", ctypes.c_bool),
    ]


class EndpointOptionsC(ctypes.Structure):
    _fields_ = [
        ("name", ctypes.c_char_p),
        ("link", LinkOptionsC),
        ("framing", ctypes.c_int),
        ("seed", ctypes.c_uint32),
        ("http_address", ctypes.c_char_p),
        ("http_port", ctypes.c_uint16),
        ("http_any_port", ctypes.c_bool),
        ("http_control", ctypes.c_bool),
        ("http_ui", ctypes.c_bool),
        ("http_allowed_hosts", ctypes.c_char_p),
        ("faults", ctypes.POINTER(FaultC)),
        ("fault_count", ctypes.c_uint32),
        ("modbus", ModbusEndpointOptionsC),
        ("mqtt", MqttOptionsC),
    ]


class PollFdC(ctypes.Structure):
    _fields_ = [("fd", ctypes.c_uint64), ("events", ctypes.c_uint32)]


class ClientOptionsC(ctypes.Structure):
    _fields_ = [
        ("link", LinkOptionsC),
        ("framing", ctypes.c_int),
        ("timeout_ms", ctypes.c_uint32),
        ("retries", ctypes.c_uint32),
        ("byte_timeout_ms", ctypes.c_uint32),
        ("mqtt", MqttOptionsC),
    ]


class _ValueText(ctypes.Structure):
    _fields_ = [("text", ctypes.c_char_p), ("text_capacity", ctypes.c_size_t)]


class _ValueUnion(ctypes.Union):
    _anonymous_ = ("_t",)
    _fields_ = [("value", _PointValue), ("_t", _ValueText)]


class ValueC(ctypes.Structure):
    """@brief elk_value_t: one value of a point, tagged by `type` (an elk_value_type_t)."""

    _anonymous_ = ("_u",)
    _fields_ = [("type", ctypes.c_int), ("_u", _ValueUnion)]


class _ActionParam(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("value", ValueC)]


class ActionInfoC(ctypes.Structure):
    """@brief elk_action_info_t: the action of a point for one trigger, with its parameters."""

    _fields_ = [("present", ctypes.c_bool), ("name", ctypes.c_char_p), ("param_count", ctypes.c_uint32),
                ("params", _ActionParam * 16)]


class ActionParamC(ctypes.Structure):
    """@brief elk_action_param_t: names one parameter of a point action."""

    _fields_ = [("device", ctypes.c_char_p), ("point", ctypes.c_char_p), ("trigger", ctypes.c_int),
                ("param", ctypes.c_char_p)]


class PointInfoC(ctypes.Structure):
    _fields_ = [("point", PointC), ("driver", ctypes.c_int), ("pinned", ctypes.c_bool),
                ("actions", ActionInfoC * 2)]


class MessageC(ctypes.Structure):
    """@brief elk_message_t: the topic, the value and the arrival time of one message of a mailbox."""

    _fields_ = [("topic", ctypes.c_char * 256), ("value", ValueC), ("text", ctypes.c_char * 256),
                ("time_ms", ctypes.c_uint64)]


class RemoteInfoC(ctypes.Structure):
    _fields_ = [
        ("name", ctypes.c_char_p),
        ("address", ctypes.c_char_p),
        ("device", IdC),
        ("ok", ctypes.c_bool),
        ("has_replied", ctypes.c_bool),
        ("age_ms", ctypes.c_uint64),
        ("sent", ctypes.c_uint64),
        ("replied", ctypes.c_uint64),
        ("failed", ctypes.c_uint64),
        ("dropped", ctypes.c_uint64),
        ("queued", ctypes.c_uint32),
        ("last_error", ctypes.c_char * 256),
    ]


class ListC(ctypes.Structure):
    _fields_ = [
        ("names", ctypes.POINTER(ctypes.c_char_p)),
        ("capacity", ctypes.c_size_t),
        ("count", ctypes.c_size_t),
    ]


class HealthC(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_int),
        ("name", ctypes.c_char_p),
        ("state", ctypes.c_int),
        ("since_ms", ctypes.c_uint64),
        ("changes", ctypes.c_uint64),
        ("detail", ctypes.c_char * 256),
    ]


class StateChangeC(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_int),
        ("name", ctypes.c_char_p),
        ("from_", ctypes.c_int),
        ("to", ctypes.c_int),
        ("changes", ctypes.c_uint64),
        ("detail", ctypes.c_char_p),
    ]


class RestartOptionsC(ctypes.Structure):
    _fields_ = [("reset", ctypes.c_bool)]


class ClientFileRecordC(ctypes.Structure):
    _fields_ = [
        ("file", ctypes.c_uint16),
        ("record", ctypes.c_uint16),
        ("count", ctypes.c_uint16),
        ("values", ctypes.POINTER(ctypes.c_uint16)),
    ]


class _ModbusRawC(ctypes.Structure):
    _fields_ = [
        ("function_code", ctypes.c_uint8),
        ("data", ctypes.POINTER(ctypes.c_uint8)),
        ("data_size", ctypes.c_size_t),
        ("reply", ctypes.POINTER(ctypes.c_uint8)),
        ("reply_capacity", ctypes.c_size_t),
        ("reply_size", ctypes.c_size_t),
    ]


class _ModbusMaskWriteC(ctypes.Structure):
    _fields_ = [
        ("address", ctypes.c_uint16),
        ("and_mask", ctypes.c_uint16),
        ("or_mask", ctypes.c_uint16),
    ]


class _ModbusReadWriteC(ctypes.Structure):
    _fields_ = [
        ("read_address", ctypes.c_uint16),
        ("read_count", ctypes.c_uint16),
        ("read_values", ctypes.POINTER(ctypes.c_uint16)),
        ("write_address", ctypes.c_uint16),
        ("write_count", ctypes.c_uint16),
        ("write_values", ctypes.POINTER(ctypes.c_uint16)),
    ]


class _ModbusDeviceIdC(ctypes.Structure):
    _fields_ = [
        ("read_code", ctypes.c_uint8),
        ("object_id", ctypes.c_uint8),
        ("out", ctypes.POINTER(ctypes.c_uint8)),
        ("out_capacity", ctypes.c_size_t),
        ("out_size", ctypes.c_size_t),
        ("conformity", ctypes.c_uint8),
    ]


class _ModbusExceptionStatusC(ctypes.Structure):
    _fields_ = [
        ("status", ctypes.c_uint8),
    ]


class _ModbusDiagnosticsC(ctypes.Structure):
    _fields_ = [
        ("sub_function", ctypes.c_uint16),
        ("data", ctypes.POINTER(ctypes.c_uint8)),
        ("data_size", ctypes.c_size_t),
        ("out", ctypes.POINTER(ctypes.c_uint8)),
        ("out_capacity", ctypes.c_size_t),
        ("out_size", ctypes.c_size_t),
    ]


class _ModbusEventCounterC(ctypes.Structure):
    _fields_ = [
        ("status", ctypes.c_uint16),
        ("event_count", ctypes.c_uint16),
    ]


class _ModbusEventLogC(ctypes.Structure):
    _fields_ = [
        ("status", ctypes.c_uint16),
        ("event_count", ctypes.c_uint16),
        ("message_count", ctypes.c_uint16),
        ("events", ctypes.POINTER(ctypes.c_uint8)),
        ("events_capacity", ctypes.c_size_t),
        ("events_size", ctypes.c_size_t),
    ]


class _ModbusServerIdC(ctypes.Structure):
    _fields_ = [
        ("out", ctypes.POINTER(ctypes.c_uint8)),
        ("out_capacity", ctypes.c_size_t),
        ("out_size", ctypes.c_size_t),
    ]


class _ModbusFileRecordsC(ctypes.Structure):
    _fields_ = [
        ("records", ctypes.POINTER(ClientFileRecordC)),
        ("count", ctypes.c_size_t),
    ]


class _ModbusFifoC(ctypes.Structure):
    _fields_ = [
        ("address", ctypes.c_uint16),
        ("values", ctypes.POINTER(ctypes.c_uint16)),
        ("values_capacity", ctypes.c_size_t),
        ("count", ctypes.c_size_t),
    ]


class _ModbusCanopenC(ctypes.Structure):
    _fields_ = [
        ("request", ctypes.POINTER(ctypes.c_uint8)),
        ("request_size", ctypes.c_size_t),
        ("reply", ctypes.POINTER(ctypes.c_uint8)),
        ("reply_capacity", ctypes.c_size_t),
        ("reply_size", ctypes.c_size_t),
    ]


class _ModbusPayloadC(ctypes.Union):
    _fields_ = [
        ("raw", _ModbusRawC),
        ("mask_write_register", _ModbusMaskWriteC),
        ("read_write_registers", _ModbusReadWriteC),
        ("read_device_identification", _ModbusDeviceIdC),
        ("read_exception_status", _ModbusExceptionStatusC),
        ("diagnostics", _ModbusDiagnosticsC),
        ("get_comm_event_counter", _ModbusEventCounterC),
        ("get_comm_event_log", _ModbusEventLogC),
        ("report_server_id", _ModbusServerIdC),
        ("file_records", _ModbusFileRecordsC),
        ("read_fifo", _ModbusFifoC),
        ("canopen", _ModbusCanopenC),
    ]


class RequestC(ctypes.Structure):
    _fields_ = [
        ("unit", ctypes.c_uint8),
        ("kind", ctypes.c_int),
        ("payload", _ModbusPayloadC),
    ]


# elk_modbus_request_kind_t
MODBUS_REQUEST_RAW, MODBUS_REQUEST_MASK_WRITE_REGISTER, MODBUS_REQUEST_READ_WRITE_REGISTERS, \
    MODBUS_REQUEST_READ_DEVICE_IDENTIFICATION, MODBUS_REQUEST_READ_EXCEPTION_STATUS, MODBUS_REQUEST_DIAGNOSTICS, \
    MODBUS_REQUEST_GET_COMM_EVENT_COUNTER, MODBUS_REQUEST_GET_COMM_EVENT_LOG, MODBUS_REQUEST_REPORT_SERVER_ID, \
    MODBUS_REQUEST_READ_FILE_RECORDS, MODBUS_REQUEST_WRITE_FILE_RECORDS, MODBUS_REQUEST_READ_FIFO, \
    MODBUS_REQUEST_CANOPEN = range(13)


FAULT_FN = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                            ctypes.POINTER(AccessC), ctypes.c_bool)


class _CustomFaultModbusC(ctypes.Structure):
    _fields_ = [
        ("fc_count", ctypes.c_uint32),
        ("fcs", ctypes.c_uint8 * 8),
        ("address_filter", ctypes.c_bool),
        ("address_first", ctypes.c_uint16),
        ("address_last", ctypes.c_uint16),
    ]


class CustomFaultC(ctypes.Structure):
    _fields_ = [
        ("name", ctypes.c_char_p),
        ("point", ctypes.c_char_p),
        ("percent", ctypes.c_uint32),
        ("every", ctypes.c_uint32),
        ("fire", ctypes.c_uint32),
        ("schedule_count", ctypes.c_uint32),
        ("schedule", _FaultStep * 8),
        ("modbus", _CustomFaultModbusC),
        ("fn", FAULT_FN),
        ("user", ctypes.c_void_p),
        ("script", ctypes.c_char_p),
        ("else_script", ctypes.c_char_p),
    ]


class FrameC(ctypes.Structure):
    _fields_ = [
        ("direction", ctypes.c_int),
        ("link", ctypes.c_int),
        ("framing", ctypes.c_int),
        ("peer", ctypes.c_char_p),
        ("data", ctypes.POINTER(ctypes.c_uint8)),
        ("size", ctypes.c_size_t),
        ("capacity", ctypes.c_size_t),
    ]


class ConnectionC(ctypes.Structure):
    _fields_ = [
        ("connected", ctypes.c_bool),
        ("id", ctypes.c_uint64),
        ("link", ctypes.c_int),
        ("peer", ctypes.c_char_p),
        ("reason", ctypes.c_int),
    ]


FRAME_FN = ctypes.CFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(FrameC))
CONNECTION_FN = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ConnectionC))
STATE_FN = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.POINTER(StateChangeC))


class HookC(ctypes.Structure):
    _fields_ = [("device", ctypes.c_char_p), ("point", ctypes.c_char_p), ("phase", ctypes.c_int),
                ("fn", HOOK_FN), ("user", ctypes.c_void_p)]


HOOK_BEFORE_READ, HOOK_BEFORE_WRITE, HOOK_AFTER_WRITE = 0, 1, 2
class _ModbusCallC(ctypes.Structure):
    _fields_ = [("unit_id", ctypes.c_uint8), ("function_code", ctypes.c_uint8),
                ("data", ctypes.POINTER(ctypes.c_uint8)), ("size", ctypes.c_size_t)]


class _MqttCallC(ctypes.Structure):
    _fields_ = [("data", ctypes.POINTER(ctypes.c_uint8)), ("size", ctypes.c_size_t)]


class _CallPayloadC(ctypes.Union):
    _fields_ = [("modbus", _ModbusCallC), ("mqtt", _MqttCallC)]


class CallC(ctypes.Structure):
    _fields_ = [("kind", ctypes.c_int), ("function", ctypes.c_char_p), ("payload", _CallPayloadC)]


class ReplyC(ctypes.Structure):
    _fields_ = [("kind", ctypes.c_int), ("modbus_exception", ctypes.c_uint8), ("data", ctypes.POINTER(ctypes.c_uint8)),
                ("capacity", ctypes.c_size_t), ("size", ctypes.c_size_t)]


FUNCTION_FN = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(CallC),
                               ctypes.POINTER(ReplyC))


class FunctionC(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("id", FunctionIdsC), ("fn", FUNCTION_FN), ("user", ctypes.c_void_p),
                ("cases", ctypes.c_char_p)]


class IdObjectC(ctypes.Structure):
    _fields_ = [("id", ctypes.c_uint8), ("value", ctypes.c_char_p)]


class FileRecordC(ctypes.Structure):
    _fields_ = [("file", ctypes.c_uint16), ("record", ctypes.c_uint16), ("count", ctypes.c_uint16),
                ("values", ctypes.POINTER(ctypes.c_uint16))]


class FifoC(ctypes.Structure):
    _fields_ = [("address", ctypes.c_uint16), ("count", ctypes.c_uint16),
                ("values", ctypes.POINTER(ctypes.c_uint16))]


class CanopenObjectC(ctypes.Structure):
    _fields_ = [("node", ctypes.c_uint8), ("subindex", ctypes.c_uint8), ("index", ctypes.c_uint16),
                ("size", ctypes.c_uint16), ("data", ctypes.POINTER(ctypes.c_uint8))]


class ModbusDeviceOptionsC(ctypes.Structure):
    _fields_ = [
        ("any_unit", ctypes.c_bool),
        ("gateway", ModbusGatewayC),
        ("file_records", ctypes.POINTER(FileRecordC)),
        ("file_record_count", ctypes.c_uint32),
        ("fifos", ctypes.POINTER(FifoC)),
        ("fifo_count", ctypes.c_uint32),
        ("canopen_objects", ctypes.POINTER(CanopenObjectC)),
        ("canopen_object_count", ctypes.c_uint32),
        ("device_id_objects", ctypes.POINTER(IdObjectC)),
        ("device_id_object_count", ctypes.c_uint32),
        ("server_id_additional_data", ctypes.POINTER(ctypes.c_uint8)),
        ("server_id_additional_data_size", ctypes.c_uint32),
        ("com_event_log", ctypes.POINTER(ctypes.c_uint8)),
        ("com_event_log_count", ctypes.c_uint32),
        ("server_id", ctypes.c_uint8),
        ("has_run_indicator", ctypes.c_bool),
        ("run_indicator", ctypes.c_uint8),
        ("exception_status", ctypes.c_uint8),
        ("com_status", ctypes.c_uint16),
    ]


class PointActionC(ctypes.Structure):
    _fields_ = [("point", ctypes.c_char_p), ("trigger", ctypes.c_int), ("body", ctypes.c_char_p)]


class DeviceOptionsC(ctypes.Structure):
    _fields_ = [
        ("name", ctypes.c_char_p),
        ("ids", IdC * PROTOCOL_COUNT),
        ("points", ctypes.POINTER(PointC)),
        ("point_count", ctypes.c_uint32),
        ("endpoints", ctypes.POINTER(ctypes.c_char_p)),
        ("endpoint_count", ctypes.c_uint32),
        ("faults", ctypes.POINTER(FaultC)),
        ("fault_count", ctypes.c_uint32),
        ("functions", ctypes.POINTER(FunctionC)),
        ("function_count", ctypes.c_uint32),
        ("custom_faults", ctypes.POINTER(CustomFaultC)),
        ("custom_fault_count", ctypes.c_uint32),
        ("machines", ctypes.POINTER(ctypes.c_char_p)),
        ("machine_count", ctypes.c_uint32),
        ("point_actions", ctypes.POINTER(PointActionC)),
        ("point_action_count", ctypes.c_uint32),
        ("modbus", ModbusDeviceOptionsC),
    ]


class RemoteOptionsC(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("options", ClientOptionsC), ("device", IdC)]


class OptionsC(ctypes.Structure):
    _fields_ = [
        ("devices", ctypes.POINTER(DeviceOptionsC)),
        ("device_count", ctypes.c_uint32),
        ("endpoints", ctypes.POINTER(EndpointOptionsC)),
        ("endpoint_count", ctypes.c_uint32),
        ("remotes", ctypes.POINTER(RemoteOptionsC)),
        ("remote_count", ctypes.c_uint32),
        ("defined_actions", ctypes.POINTER(ctypes.c_char_p)),
        ("defined_action_count", ctypes.c_uint32),
        ("tui_ms", ctypes.c_uint32),
        ("check_only", ctypes.c_bool),
    ]
LOG_FN = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int, ctypes.c_char_p)


def _candidates():
    env = os.environ.get("ELK_LIB")
    if env:
        # An explicit path never falls back silently.
        return [env], True
    here = Path(__file__).resolve().parent
    name = "elk.dll" if os.name == "nt" else "libelk.dylib" if sys.platform == "darwin" else "libelk.so"
    found = [str(here / name), str(here.parent.parent / name)]
    found.append(ctypes.util.find_library("elk"))
    return [c for c in found if c], False


def _load():
    candidates, explicit = _candidates()
    tried = []
    for cand in candidates:
        if os.sep in cand and not os.path.exists(cand):
            tried.append(f"{cand} (missing)")
            continue
        try:
            return ctypes.CDLL(cand)
        except OSError as exc:
            tried.append(f"{cand} ({exc})")
    where = "ELK_LIB" if explicit else "the package directory, the checkout root or the system"
    raise ImportError(
        "cannot load the elk library from " + where + "; tried: " + ", ".join(tried or ["nothing"]) +
        ". Build it with `make lib` and set ELK_LIB=/path/to/libelk.so (libelk.dylib on macOS, elk.dll on Windows), "
        "or run `make python` and install ./python.")


lib = _load()

_c = ctypes
_p = ctypes.POINTER
_ptr = _c.c_void_p


def _sig(name, restype, *argtypes):
    fn = getattr(lib, name)
    fn.restype = restype
    fn.argtypes = list(argtypes)


_sig("elk_version", _c.c_char_p)
_sig("elk_create", _c.c_int, _p(_ptr))
_sig("elk_destroy", None, _ptr)
_sig("elk_last_error", _c.c_char_p, _ptr)
_sig("elk_load_config", _c.c_int, _ptr, _c.c_int, _c.c_char_p, _p(OptionsC))
_sig("elk_add_device", _c.c_int, _ptr, _p(DeviceOptionsC))
_sig("elk_remove_device", _c.c_int, _ptr, _c.c_char_p)
_sig("elk_list", _c.c_int, _ptr, _c.c_int, _c.c_char_p, _p(ListC))
_sig("elk_device_info", _c.c_int, _ptr, _c.c_char_p, _p(DeviceInfoC))
OBJECT_ENDPOINT, OBJECT_REMOTE, OBJECT_DEVICE, OBJECT_POINT, OBJECT_CUSTOM_FAULT = 0, 1, 2, 3, 4  # elk_object_kind_t
_sig("elk_point_info", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p, _p(PointInfoC))
_sig("elk_set_action_param", _c.c_int, _ptr, _p(ActionParamC), _p(ValueC))
_sig("elk_get_action_param", _c.c_int, _ptr, _p(ActionParamC), _p(ValueC))
_sig("elk_device_add_point", _c.c_int, _ptr, _c.c_char_p, _p(PointC))
_sig("elk_set_ids", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p, _p(IdC), _c.c_size_t, _c.c_int)
_sig("elk_set_fault", _c.c_int, _ptr, _p(FaultOwnerC), _p(FaultC))
_sig("elk_clear_fault", _c.c_int, _ptr, _p(FaultOwnerC), _c.c_int)
_sig("elk_get_fault", _c.c_int, _ptr, _p(FaultOwnerC), _c.c_int, _p(FaultC))
_sig("elk_set_custom_fault", _c.c_int, _ptr, _c.c_char_p, _p(CustomFaultC))
_sig("elk_clear_custom_fault", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p)
_sig("elk_custom_fault_info", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p, _p(CustomFaultC))
_sig("elk_modbus_device_read_registers", _c.c_int, _ptr, _c.c_char_p, _c.c_int, _c.c_uint32, _c.c_uint32, _p(_c.c_uint16))
_sig("elk_modbus_device_write_registers", _c.c_int, _ptr, _c.c_char_p, _c.c_int, _c.c_uint32, _c.c_uint32, _p(_c.c_uint16))
_sig("elk_device_read", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p, _p(ValueC))
_sig("elk_device_write", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p, _p(ValueC), _c.c_int)
_sig("elk_device_release", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p)
_sig("elk_device_add_endpoint", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p)
_sig("elk_device_remove_endpoint", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p)
_sig("elk_modbus_device_set_any_unit", _c.c_int, _ptr, _c.c_char_p, _c.c_bool)
_sig("elk_modbus_device_set_gateway", _c.c_int, _ptr, _c.c_char_p, _p(ModbusGatewayC))
_sig("elk_set_hook", _c.c_int, _ptr, _p(HookC))
_sig("elk_device_add_function", _c.c_int, _ptr, _c.c_char_p, _p(FunctionC))
_sig("elk_device_remove_function", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p)
_sig("elk_device_remove_point", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p)
_sig("elk_modbus_device_add_file_record", _c.c_int, _ptr, _c.c_char_p, _p(FileRecordC))
_sig("elk_modbus_device_remove_file_record", _c.c_int, _ptr, _c.c_char_p, _p(FileRecordC))
_sig("elk_device_read_file_records", _c.c_int, _ptr, _c.c_char_p, _c.c_uint16, _c.c_uint16, _c.c_uint16,
     _p(_c.c_uint16))
_sig("elk_device_write_file_records", _c.c_int, _ptr, _c.c_char_p, _c.c_uint16, _c.c_uint16, _c.c_uint16,
     _p(_c.c_uint16))
_sig("elk_modbus_device_add_fifo", _c.c_int, _ptr, _c.c_char_p, _p(FifoC))
_sig("elk_modbus_device_remove_fifo", _c.c_int, _ptr, _c.c_char_p, _p(FifoC))
_sig("elk_device_set_fifo", _c.c_int, _ptr, _c.c_char_p, _c.c_uint16, _c.c_uint16, _p(_c.c_uint16))
_sig("elk_modbus_device_add_canopen_object", _c.c_int, _ptr, _c.c_char_p, _p(CanopenObjectC))
_sig("elk_modbus_device_remove_canopen_object", _c.c_int, _ptr, _c.c_char_p, _p(CanopenObjectC))
_sig("elk_device_read_canopen", _c.c_int, _ptr, _c.c_char_p, _c.c_uint8, _c.c_uint16, _c.c_uint8,
     _c.c_uint16, _c.c_uint16, _p(_c.c_uint8))
_sig("elk_device_write_canopen", _c.c_int, _ptr, _c.c_char_p, _c.c_uint8, _c.c_uint16, _c.c_uint8,
     _c.c_uint16, _c.c_uint16, _p(_c.c_uint8))
_sig("elk_add_endpoint", _c.c_int, _ptr, _p(EndpointOptionsC))
_sig("elk_build", _c.c_int, _p(OptionsC), _p(_ptr))
_sig("elk_endpoint_check", _c.c_int, _ptr, _p(EndpointOptionsC))
_sig("elk_modbus_probe", _c.c_int, _p(EndpointOptionsC), _c.c_uint8, _c.c_uint32)
_sig("elk_client_open", _c.c_int, _p(ClientOptionsC), _p(_ptr))
_sig("elk_add_remote", _c.c_int, _ptr, _c.c_char_p, _p(ClientOptionsC), _p(IdC))
_sig("elk_remove_remote", _c.c_int, _ptr, _c.c_char_p)
_sig("elk_remote_info", _c.c_int, _ptr, _c.c_char_p, _p(RemoteInfoC))
_sig("elk_endpoint_restart", _c.c_int, _ptr, _c.c_char_p, _p(RestartOptionsC))
_sig("elk_set_state_hook", _c.c_int, _ptr, STATE_FN, _ptr)
_sig("elk_health", _c.c_int, _ptr, _c.c_int, _c.c_char_p, _p(HealthC))
_sig("elk_remote_write", _c.c_int, _ptr, _c.c_char_p, _p(TargetC), _p(ValueC))
_sig("elk_remote_read", _c.c_int, _ptr, _c.c_char_p, _p(TargetC), _c.c_char_p, _c.c_char_p)
_sig("elk_client_close", None, _ptr)
_sig("elk_client_last_error", _c.c_char_p, _ptr)
_sig("elk_modbus_last_exception", _c.c_uint8, _ptr)
_sig("elk_client_connect", _c.c_int, _ptr)
_sig("elk_modbus_request", _c.c_int, _ptr, _p(RequestC))
_sig("elk_modbus_decode_frame", _c.c_int, _c.c_char_p, _c.c_size_t, _c.c_int, _c.c_int, _c.c_bool, _c.c_char_p,
     _c.c_size_t, _p(_c.c_size_t))
_sig("elk_mqtt_decode_packet", _c.c_int, _c.c_char_p, _c.c_size_t, _c.c_bool, _c.c_char_p, _c.c_size_t,
     _c.POINTER(_c.c_size_t))
_sig("elk_mailbox_create", _c.c_int, _p(_ptr))
_sig("elk_mailbox_destroy", None, _ptr)
_sig("elk_client_subscribe", _c.c_int, _ptr, _p(TargetC), _ptr)
_sig("elk_client_unsubscribe", _c.c_int, _ptr, _p(TargetC), _ptr)
_sig("elk_mailbox_receive", _c.c_int, _ptr, _c.c_uint32, _p(MessageC))
_sig("elk_mailbox_dropped", _c.c_uint64, _ptr)
_sig("elk_client_read", _c.c_int, _ptr, _p(TargetC), _p(ValueC))
_sig("elk_client_write", _c.c_int, _ptr, _p(TargetC), _p(ValueC))
_sig("elk_modbus_registers_to_value", _c.c_int, _p(_c.c_uint16), _c.c_size_t, _c.c_int, _c.c_int, _c.c_int, _p(ValueC))
_sig("elk_modbus_value_to_registers", _c.c_int, _p(ValueC), _c.c_int, _c.c_int, _p(_c.c_uint16), _p(_c.c_size_t))
_sig("elk_modbus_rtu_timing", None, _c.c_uint32, _c.c_uint32, _p(_c.c_uint32), _p(_c.c_uint32))
_sig("elk_now_ms", _c.c_uint64)
_sig("elk_step", _c.c_int, _ptr, _c.c_int)
_sig("elk_set_tui", _c.c_int, _ptr, _c.c_uint32)
_sig("elk_stop_endpoint", _c.c_int, _ptr, _c.c_char_p)
_sig("elk_poll_fds", _c.c_int, _ptr, _p(PollFdC), _c.c_size_t, _p(_c.c_size_t), _p(_c.c_int))
_sig("elk_remove_endpoint", None, _ptr, _c.c_char_p)
_sig("elk_endpoint_metrics", _c.c_int, _ptr, _c.c_char_p, _c.c_char_p, _c.c_size_t, _p(_c.c_size_t))
_sig("elk_endpoint_pty_name", _c.c_char_p, _ptr, _c.c_char_p)
_sig("elk_get_endpoint_options", _c.c_int, _ptr, _c.c_char_p, _p(EndpointOptionsC))
_sig("elk_endpoint_set_frame_hook", _c.c_int, _ptr, _c.c_char_p, FRAME_FN, _ptr)
_sig("elk_endpoint_set_connection_hook", _c.c_int, _ptr, _c.c_char_p, CONNECTION_FN, _ptr)
_sig("elk_set_log_sink", None, LOG_FN, _ptr)
_sig("elk_set_log_level", None, _c.c_int)
_sig("elk_set_log_format", None, _c.c_int)

LIBRARY_VERSION = lib.elk_version().decode()
if LIBRARY_VERSION.split(".")[:2] != VERSION.split(".")[:2]:
    raise ImportError(
        f"libelk {LIBRARY_VERSION} does not match the Python package {VERSION}; "
        "use a library with the same major.minor version")
