"""Bundles the headers a C node of the playground may include into one JSON file.

Usage: headers.py OUT XCC_INCLUDE_DIR ELK_H

The playground's C compiler (xcc's cc.wasm) reads them from an in-memory file system: xcc's libc
headers under /usr/include, and include/elk.h next to them, so `#include <elk.h>` works.
"""
import json
import pathlib
import sys

out, xcc_include, elk_h = sys.argv[1:4]
root = pathlib.Path(xcc_include)
files = {f"/usr/include/{p.relative_to(root).as_posix()}": p.read_text() for p in sorted(root.rglob("*.h"))}
files["/usr/include/elk.h"] = pathlib.Path(elk_h).read_text()
include = pathlib.Path(elk_h).parent
for extra in sorted(include.rglob("*.h")):
    files[f"/usr/include/{extra.relative_to(include).as_posix()}"] = extra.read_text()
pathlib.Path(out).write_text(json.dumps(files, sort_keys=True))
