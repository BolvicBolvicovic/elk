// Python nodes: Pyodide (CPython for WebAssembly) loads on the first run with a Python node, with the
// library as a side module (libelk.so) in Pyodide's own instance and the python/elk package
// on its file system. Such a run uses that instance for every node, Scheme and C included, so all
// nodes share one context, created by Python.

import { fetchBytes } from './elk.js';

const PYODIDE_VERSION = '314.0.8';
const LIB = '/elk/libelk.so';
const FILE = 'node.py';

// Reports every elk.Client to the page through _opened (set from JavaScript), so the graph
// shows it with the node that runs it.
const TRACK = `
def _track(init):
    def tracked(self, transport="tcp", address="127.0.0.1", port=None, *args, **kw):
        init(self, transport, address, port, *args, **kw)
        name = transport if isinstance(transport, str) else elk.Transport(transport).name.lower().replace("_", "-")
        _opened(name, address, 1502 if port is None else port)
    return tracked
elk.Client.__init__ = _track(elk.Client.__init__)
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
	py.runPython(`import os, sys\nos.environ["ELK_LIB"] = "${LIB}"\nsys.path.insert(0, "/elk")\nimport elk\nctx = None`);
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
		// A fresh context owned by Python, attached to the step loop; closes the previous one.
		context() {
			const old = g.get('ctx');
			if (old) {
				M._wasm_detach(old._h);
				old.close();
				M._wasm_reset();
			}
			py.runPython('ctx = elk.Context()');
			const h = g.get('ctx')._h;
			M._wasm_attach(h);
			return h;
		},
		// Runs a node's top level, then its setup(ctx); returns its tick() if it has one.
		run(node) {
			const ns = py.runPython('{}');
			try {
				py.runPython(node.source, { globals: ns, filename: FILE });
				ns.get('setup')?.(g.get('ctx'));
			} catch (err) {
				throw pyError(err);
			}
			const tick = ns.get('tick');
			return tick && (() => {
				try {
					tick();
				} catch (err) {
					throw pyError(err);
				}
			});
		},
	};
}
