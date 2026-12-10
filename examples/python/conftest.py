"""pytest fixture: a served meter per test. Run with
   ELK_LIB=$PWD/libelk.so PYTHONPATH=python python3 -m pytest examples/python
"""
import pytest

import elk

CONFIG = """
(endpoint "ep" (transport tcp) (port 15020))
(device "meter" (id (modbus 1))
  (point "holding-0" (id (modbus (holding 0))) readable writable (static 42))
  (point "input-0" (id (modbus (input 0))) readable (type float32) (static 230.0)))
"""


@pytest.fixture
def meter():
    # http_control lets a test inject faults over loopback HTTP (docs/user/observability/api/control-api.md).
    with elk.serve(config_text=CONFIG, port=0, http_address="127.0.0.1",
                      http_port=0, http_control=True) as srv:
        srv.http_port = srv.endpoint.http_port
        yield srv


@pytest.fixture
def station():
    """The pump station of pump_station.py: served on free ports, closed after the test."""
    import pump_station
    elk.set_log_level("off")
    with pump_station.running_station() as st:
        yield st
    elk.set_log_level("info")
