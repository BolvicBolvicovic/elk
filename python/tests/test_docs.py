"""Runs the Python examples of the Python docs, so a stale example fails the tests.

Every ```python block of python/README.md, docs/user/python/*.md and docs/user/library/*.md must compile. A block that starts
with an `import` line is a complete program and is executed from the repository root, unless it is
listed in EXTERNAL because it needs something the repository does not have. The other blocks are
excerpts (most of examples/python/pump_station.py, which `make python-examples` runs).
"""
import ast
import os
import re
import subprocess
import sys
import unittest
from pathlib import Path

import elk

ROOT = Path(__file__).resolve().parents[2]
PAGES = ([ROOT / "python" / "README.md"] + sorted((ROOT / "docs" / "user" / "python").glob("*.md")) +
         sorted((ROOT / "docs" / "user" / "library").glob("*.md")))

# (page, text of the block) -> why it is not run.
EXTERNAL = {
    ("python-client.md", "port=1502, unit=1, timeout_ms=1000"): "a server on 127.0.0.1:1502",
}


def blocks(page):
    """The ```python blocks of a page as (line number, source) pairs."""
    text = page.read_text(encoding="utf-8")
    return [(text.count("\n", 0, m.start()) + 2, m.group(1))
            for m in re.finditer(r"^```python\n(.*?)^```$", text, re.M | re.S)]


def external(page, source):
    return next((key for key in EXTERNAL if key[0] == page.name and key[1] in source), None)


class DocExamplesTest(unittest.TestCase):
    def test_blocks_compile(self):
        for page in PAGES:
            for line, source in blocks(page):
                with self.subTest(page=page.name, line=line):
                    compile(source, f"{page.name}:{line}", "exec", flags=ast.PyCF_ALLOW_TOP_LEVEL_AWAIT)

    def test_complete_programs_run(self):
        env = dict(os.environ, PYTHONPATH=str(Path(elk.__file__).resolve().parents[1]))
        used, ran = set(), 0
        for page in PAGES:
            for line, source in blocks(page):
                if not source.startswith("import "):
                    continue
                key = external(page, source)
                if key:
                    used.add(key)
                    continue
                with self.subTest(page=page.name, line=line):
                    done = subprocess.run([sys.executable, "-c", source], cwd=ROOT, env=env, timeout=60,
                                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                    self.assertEqual(done.returncode, 0, f"{page.name}:{line} failed:\n{done.stdout}")
                    ran += 1
        self.assertEqual(used, set(EXTERNAL), "an EXTERNAL entry matches no block")
        self.assertGreaterEqual(ran, 3)


if __name__ == "__main__":
    unittest.main()
