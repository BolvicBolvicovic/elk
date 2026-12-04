"""Bundles the headers a C node of the playground may include into one JSON file.

Usage: playground_headers.py OUT XCC_INCLUDE_DIR MOGBUS_H

The playground's C compiler (xcc's cc.wasm) reads them from an in-memory file system: xcc's libc
headers under /usr/include, and include/mogbus.h next to them, so `#include <mogbus.h>` works.
"""
import json
import pathlib
import sys

out, xcc_include, mogbus_h = sys.argv[1:4]
root = pathlib.Path(xcc_include)
files = {f"/usr/include/{p.relative_to(root).as_posix()}": p.read_text() for p in sorted(root.rglob("*.h"))}
files["/usr/include/mogbus.h"] = pathlib.Path(mogbus_h).read_text()
pathlib.Path(out).write_text(json.dumps(files, sort_keys=True))
