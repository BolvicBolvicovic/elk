"""Helpers shared by the Python test modules."""

import socket
import struct


def free_port(kind=socket.SOCK_STREAM):
    """A port that was free on 127.0.0.1 a moment ago (TCP by default, `socket.SOCK_DGRAM` for UDP)."""
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def mbap_send(sock, unit, address, count=1, fc=3):
    """Sends an MBAP read request (transaction 1) without waiting for the reply."""
    sock.sendall(struct.pack(">HHHBBHH", 1, 0, 6, unit, fc, address, count))
