// Python nodes: Pyodide (CPython for WebAssembly) loads on the first run with a Python node, with the
// library as a side module (libelk.so) in Pyodide's own instance and the python/elk package
// on its file system. Such a run uses that instance for every node, Scheme and C included; each
// node has its own context, which a Python node builds from the BuildDesc its setup() returns.

import { fetchBytes } from './elk.js';

const PYODIDE_VERSION = '314.0.8';
const LIB = '/elk/libelk.so';
const FILE = 'node.py';

// Reports every elk.Client to the page through _opened (set from JavaScript), so the graph
// shows it with the node that runs it.
const TRACK = `
def _track(init):
    def tracked(self, link="tcp", framing="mbap", address="127.0.0.1", port=None, *args, **kw):
        init(self, link, framing, address, port, *args, **kw)
        lk = link if isinstance(link, str) else elk.Link(link).name.lower()
        fr = framing if isinstance(framing, str) else elk.Framing(framing).name.lower()
        name = lk if fr == "mbap" else f"{fr}-{lk}"
        _opened(name, address, 1502 if port is None else port)
    return tracked
elk.Client.__init__ = _track(elk.Client.__init__)


def _make_context(ns):
    setup = ns.get("setup")
    description = setup() if setup else None
    return elk.Context() if description is None else elk.Context.build(description)
`;

// A Python exception as an Error: its last traceback line, and the line in the node.
function pyError(err) {
	const lines = String(err.message).trim().split('\n');
	const frames = [...String(err.message).matchAll(new RegExp(`File "${FILE}", line (\\d+)`, 'g'))];
	const e = new Error(lines.at(-1));
	e.line = frames.length ? Number(frames.at(-1)[1]) : null;
	return e;
}

// opened(transport, host, port) runs for each elk.Client a node creates (an AsyncClient makes one).
export async function loadPython(log, stderr, opened) {
	const url = globalThis.PYODIDE_URL ?? `https://cdn.jsdelivr.net/pyodide/v${PYODIDE_VERSION}/full/pyodide.mjs`;
	const { loadPyodide } = await import(url);
	const py = await loadPyodide({
		indexURL: url.slice(0, url.lastIndexOf('/') + 1),
		stdout: (t) => log('info', t),
		stderr,
	});
	py.FS.mkdirTree('/elk/elk');
	await Promise.all(['libelk.so', 'py/elk/__init__.py', 'py/elk/_lib.py', 'py/elk/core.py']
		.map(async (f) => py.FS.writeFile(`/elk/${f.replace('py/', '')}`, await fetchBytes(f))));
	const g = py.globals;
	py.runPython(`import os, sys\nos.environ["ELK_LIB"] = "${LIB}"\nsys.path.insert(0, "/elk")\nimport elk`);
	g.set('_opened', opened);
	py.runPython(TRACK);

	// The library's functions as the main module names them (_elk_create), over Pyodide's heap.
	const lib = py._module.LDSO.loadedLibsByName[LIB].exports;
	const M = new Proxy(py._module, {
		get: (m, k) => {
			if (k === 'wasmMemory') return m.memory;
			if (typeof k === 'string' && k[0] === '_' && k.slice(1) in lib) return lib[k.slice(1)];
			return m[k];
		},
	});

	return {
		M,
		// Runs a node's top level, builds its context from what its setup() returns (an empty context
		// without a setup), and registers it with mb; returns its loop(ctx) if it has one.
		run(node, mb) {
			const ns = py.runPython('{}');
			let ctx;
			try {
				py.runPython(node.source, { globals: ns, filename: FILE });
				ctx = g.get('_make_context')(ns);
			} catch (err) {
				throw pyError(err);
			}
			mb.adopt(node.id, ctx._h, () => ctx.close());
			const loop = ns.get('loop');
			return loop && (() => {
				try {
					loop(ctx);
				} catch (err) {
					throw pyError(err);
				}
			});
		},
	};
}
