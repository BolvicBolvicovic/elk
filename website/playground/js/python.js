// Python nodes: Pyodide (CPython for WebAssembly) loads on the first run with a Python node, with the
// library as a side module (libmogbus.so) in Pyodide's own instance and the python/mogbus package
// on its file system. Such a run uses that instance for every node, Scheme and C included, so all
// nodes share one context, created by Python.

import { fetchBytes } from './mogbus.js';

const PYODIDE_VERSION = '314.0.8';
const LIB = '/mogbus/libmogbus.so';
const FILE = 'node.py';

// A Python exception as an Error: its last traceback line, and the line in the node.
function pyError(err) {
	const lines = String(err.message).trim().split('\n');
	const frames = [...String(err.message).matchAll(new RegExp(`File "${FILE}", line (\\d+)`, 'g'))];
	const e = new Error(lines.at(-1));
	e.line = frames.length ? Number(frames.at(-1)[1]) : null;
	return e;
}

export async function loadPython(log) {
	const url = globalThis.PYODIDE_URL ?? `https://cdn.jsdelivr.net/pyodide/v${PYODIDE_VERSION}/full/pyodide.mjs`;
	const { loadPyodide } = await import(url);
	const py = await loadPyodide({
		indexURL: url.slice(0, url.lastIndexOf('/') + 1),
		stdout: (t) => log('info', t),
		stderr: (t) => log('warn', t),
	});
	py.FS.mkdirTree('/mogbus/mogbus');
	await Promise.all(['libmogbus.so', 'py/mogbus/__init__.py', 'py/mogbus/_lib.py', 'py/mogbus/core.py']
		.map(async (f) => py.FS.writeFile(`/mogbus/${f.replace('py/', '')}`, await fetchBytes(f))));
	const g = py.globals;
	py.runPython(`import os, sys\nos.environ["MOGBUS_LIB"] = "${LIB}"\nsys.path.insert(0, "/mogbus")\nimport mogbus\nctx = None`);

	// The library's functions as the main module names them (_mogbus_create), over Pyodide's heap.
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
			py.runPython('ctx = mogbus.Context()');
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
