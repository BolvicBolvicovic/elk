"""Builds the playground's completion data from the single sources of each language.

Usage: completions.py OUT

- C: the declarations and Doxygen briefs of include/elk.h (functions, types, enum constants,
  struct fields).
- Python: the public classes, methods and functions of python/elk/core.py and their briefs.
- Scheme: the config reference entries listed in docs/site.json: key, summary, syntax line, the
  forms it is valid in and its page on the docs site.
"""
import ast
import json
import pathlib
import re
import sys


def brief(comment):
    """The @brief of a Doxygen comment (or its first sentence), on one line."""
    text = re.sub(r"^\s*\*+ ?", "", comment, flags=re.M)
    m = re.search(r"@brief\s+(.*?)(?:\n\s*\n|\n\s*@|$)", text, re.S)
    return " ".join((m.group(1) if m else text.strip().split("\n\n")[0]).split())


def c_items(header):
    items = []
    for m in re.finditer(r"/\*\*((?:(?!\*/).)*)\*/\s*ELK_API\s+([^;]*?)\b(elk_\w+)\s*\(([^;]*?)\);", header, re.S):
        ret, name, params = " ".join(m.group(2).split()), m.group(3), " ".join(m.group(4).split())
        items.append({"label": name, "type": "function", "detail": f"{ret} {name}({params})",
                      "info": brief(m.group(1)), "params": params})
    for m in re.finditer(r"/\*\*((?:(?!\*/).)*)\*/\s*(?:struct|enum|union)\s+(elk_\w+_t)\b", header, re.S):
        items.append({"label": m.group(2), "type": "type", "info": brief(m.group(1))})
    for m in re.finditer(r"enum\s+(elk_\w+_t)\s*\{(.*?)\};", header, re.S):
        for c in re.finditer(r"^\s*(ELK_[A-Z0-9_]+)\b[^\n]*?(?:/\*\*<\s*(.*?)\s*\*/)?\s*$", m.group(2), re.M):
            items.append({"label": c.group(1), "type": "constant", "detail": m.group(1), "info": c.group(2) or ""})
    for m in re.finditer(r"^struct\s+(elk_\w+_t)\s*\{(.*?)^\};", header, re.S | re.M):
        for f in re.finditer(r"^\t+[^\t/{}][^;\n]*?[\s*](\w+)(?:\[[^\]]*\])?;\s*(?:/\*\*<\s*(.*?)\s*\*/)?", m.group(2), re.M):
            items.append({"label": f.group(1), "type": "property", "detail": m.group(1), "info": f.group(2) or ""})
    return items


def py_doc(node):
    doc = ast.get_docstring(node) or ""
    return brief(doc) if doc else ""


def py_items(source):
    items = []
    for node in ast.parse(source).body:
        if isinstance(node, ast.FunctionDef) and not node.name.startswith("_"):
            items.append({"label": node.name, "type": "function", "detail": f"{node.name}({ast.unparse(node.args)})",
                          "info": py_doc(node), "module": True})
        if not isinstance(node, ast.ClassDef) or node.name.startswith("_"):
            continue
        init = next((f for f in node.body if isinstance(f, ast.FunctionDef) and f.name == "__init__"), None)
        args = ast.unparse(init.args).removeprefix("self, ").removeprefix("self") if init else ""
        items.append({"label": node.name, "type": "class", "detail": f"{node.name}({args})", "info": py_doc(node),
                      "module": True})
        for f in node.body:
            if isinstance(f, ast.FunctionDef) and not f.name.startswith("_"):
                prop = any(isinstance(d, ast.Name) and d.id == "property" for d in f.decorator_list)
                args = ast.unparse(f.args).removeprefix("self, ").removeprefix("self")
                returns = ast.unparse(f.returns).strip("'\"") if f.returns else ""
                returns = re.sub(r"^Optional\[(.*)\]$", r"\1", returns)
                items.append({"label": f.name, "type": "property" if prop else "method", "cls": node.name,
                              "detail": f"{node.name}.{f.name}" + ("" if prop else f"({args})"), "info": py_doc(f),
                              "returns": returns})
            elif isinstance(f, ast.Assign) and all(isinstance(t, ast.Name) and t.id.isupper() for t in f.targets):
                for t in f.targets:
                    items.append({"label": t.id, "type": "constant", "cls": node.name, "detail": f"{node.name}.{t.id}",
                                  "info": ""})
    return items


def scheme_items(manifest):
    pages = []

    def walk(x):
        if isinstance(x, dict):
            pages.extend(x.get("entries", []))
            for v in x.values():
                walk(v)
        elif isinstance(x, list):
            for v in x:
                walk(v)
    walk(manifest)
    items = []
    for src in pages:
        text = pathlib.Path(src).read_text()
        path = re.findall(r"\(([a-z0-9|-]+)", text.split("\n", 1)[0]) if text.startswith("# `(") else []
        if not path or not src.startswith("docs/user/config/"):
            continue
        summary = re.search(r"\n\n(.+?)\n\n", text, re.S)
        syntax = re.search(r"## Syntax\n\n```scheme\n(.*?)\n```", text, re.S)
        valid = re.search(r"## Valid in\n\n((?:- .*\n?)+)", text)
        parents = set(path[-2].split("|") if len(path) > 1 else [])	# `(endpoint (transport ...))`: transport in endpoint
        for line in valid.group(1).splitlines() if valid else []:
            forms = re.findall(r"`\(([a-z0-9-]+) \.\.\.\)`", line)
            parents.update(forms)
            if "top level" in line:
                parents.add("")
            elif not forms and src.startswith("docs/user/config/endpoint/"):
                parents.add("endpoint")
        value = re.search(r"\(([a-z0-9-]+) ([a-z0-9-]+)\)+`", text.split("\n", 1)[0])	# `(fault (kind drop))`
        for label in [" ".join(value.groups())] if value else path[-1].split("|"):	# `(coil|discrete ...)`
            items.append({"label": label, "info": " ".join(summary.group(1).split()) if summary else "",
                          "syntax": syntax.group(1) if syntax else "", "parents": sorted(parents),
                          "url": "../docs/" + src.removeprefix("docs/").removesuffix(".md") + ".html"})
            # The rows of its Behaviour table, `| `(from N)` | meaning | default |`, are its sub-keys.
            for row in re.finditer(r"^\| `\(([a-z0-9-]+)([^`]*)\)` \| ([^|]*)\|", text, re.M):
                items.append({"label": row.group(1), "info": row.group(3).strip(), "parents": [label],
                              "syntax": f"({row.group(1)}{row.group(2)})", "url": items[-1]["url"]})
    return items


out = sys.argv[1]
data = {
    "c": c_items("\n".join(p.read_text() for p in [pathlib.Path("include/elk.h"), *sorted(pathlib.Path("include/elk_protocols").glob("*.h"))])),
    "python": py_items(pathlib.Path("python/elk/core.py").read_text()),
    "scheme": scheme_items(json.loads(pathlib.Path("docs/site.json").read_text())),
}
pathlib.Path(out).write_text(json.dumps(data, sort_keys=True, separators=(",", ":")))
