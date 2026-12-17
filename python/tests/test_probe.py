"""tools/modbus_probe.py: file records, FIFO and raw function codes against an in-process endpoint."""
import subprocess
import sys
import unittest
from pathlib import Path

import elk

PROBE = Path(__file__).resolve().parents[2] / "tools" / "modbus_probe.py"


class ProbeTest(unittest.TestCase):
    def setUp(self):
        if not PROBE.exists():
            self.skipTest("tools/modbus_probe.py not found")
        self.ctx = elk.Context()
        self.addCleanup(self.ctx.close)
        dev = self.ctx.add_device(1)
        dev.add_point("holding", 0, "u16", 7)
        dev.add_file_record(1, 1, [1, 2, 3])
        dev.add_fifo(0, [5, 6, 7])
        dev.add_endpoint("ep")
        endpoint = self.ctx.serve(port=0, name="ep").start()
        self.port = endpoint.port
        self.addCleanup(endpoint.close)

    def probe(self, *args, ok=True):
        done = subprocess.run([sys.executable, str(PROBE), "--port", str(self.port), *args],
                              capture_output=True, text=True, timeout=20)
        if ok:
            self.assertEqual(done.returncode, 0, done.stderr)
        return done

    def test_file_records_roundtrip(self):
        self.assertEqual(self.probe("read-file", "1", "1", "3").stdout.strip(), "[1, 2, 3]")
        self.assertEqual(self.probe("write-file", "1", "2", "20", "0x1F").stdout.strip(), "ok")
        self.assertEqual(self.probe("read-file", "1", "1", "3").stdout.strip(), "[1, 20, 31]")
        done = self.probe("read-file", "9", "1", ok=False)
        self.assertEqual(done.returncode, 1)
        self.assertIn("exception 0x02", done.stderr)

    def test_fifo(self):
        self.assertEqual(self.probe("read-fifo", "0").stdout.strip(), "[5, 6, 7]")
        self.assertIn("exception 0x02", self.probe("read-fifo", "5", ok=False).stderr)

    def test_raw_prints_the_reply_pdu_even_for_exceptions(self):
        self.assertEqual(self.probe("raw", "0x03", "0000 0001").stdout.strip(), "03020007")
        self.assertEqual(self.probe("raw", "3", "0000FFFF").stdout.strip(), "8303")   # illegal data value
        self.assertEqual(self.probe("raw", "99").stdout.strip(), "e301")              # illegal function
        self.assertEqual(self.probe("raw", "0", ok=False).returncode, 1)
        self.assertEqual(self.probe("raw", "3", "xyz", ok=False).returncode, 1)


if __name__ == "__main__":
    unittest.main()
