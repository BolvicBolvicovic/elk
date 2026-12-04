// The playground runtime, a module worker: owns the wasm library and one context, runs the nodes
// the page sends (Scheme configs, C and Python code), steps the servers and reports their state.
// User code may block or loop here without freezing the page; the page restarts the worker to stop.

import createMogbus from '../mogbus.mjs';
import { Mogbus } from './mogbus.js';
import { runC } from './c.js';
import { loadPython } from './python.js';

const STEP_MS = 10;
const SNAPSHOT_MS = 250;
const TICK_MS = 1000;

const log = (level, text, node = null) => postMessage({ type: 'log', level, text, node });

let mb = new Mogbus(await createMogbus({
	print: (t) => log('info', t),
	printErr: (t) => log('warn', t),
}));

// How each language runs a node: it adds devices and servers to the context and may return a
// tick() to call every second. Errors are thrown; a compiler error carries the source `line`.
const runners = {
	scheme: (node) => mb.loadConfig(node.source),
	c: async (node) => {
		const exports = await runC(mb, node.source);
		exports.setup(mb.ctx);
		return exports.tick;
	},
	python: (node) => python.run(node),
};

let timer = 0;
let python = null;	// once a run had a Python node, every later run uses Pyodide's instance

async function run(nodes) {
	clearInterval(timer);
	if (!python && nodes.some((n) => n.lang === 'python')) {
		mb.destroy();
		log('info', 'loading Python (the first time downloads about 7 MB)');
		try {
			python = await loadPython(log);
		} catch (err) {
			postMessage({ type: 'error', node: nodes.find((n) => n.lang === 'python').id, text: `cannot load Python: ${err.message}`, line: null });
			return;
		}
		mb = new Mogbus(python.M);
	}
	if (python) {
		mb.ctx = python.context();
	} else {
		mb.destroy();
		mb.create();
	}
	const ticks = [];
	const owners = {};	// unit id -> the node that added the device
	for (const node of nodes) {
		try {
			const tick = await runners[node.lang](node);
			if (tick) ticks.push({ node, tick });
			for (const d of mb.snapshot().devices) owners[d.unit] ??= node.id;
		} catch (err) {
			postMessage({ type: 'error', node: node.id, text: err.message, line: err.line ?? null });
			return;
		}
	}
	log('info', `running ${nodes.length} node${nodes.length === 1 ? '' : 's'}`);
	let lastState = 0;
	let lastTick = performance.now();
	timer = setInterval(() => {
		mb.m._wasm_step();
		const now = performance.now();
		if (now - lastTick >= TICK_MS) {
			lastTick = now;
			for (const t of ticks) {
				try {
					t.tick();
				} catch (err) {
					log('error', `${err.message} (in tick)`);
				}
			}
		}
		if (now - lastState >= SNAPSHOT_MS) {
			lastState = now;
			postMessage({ type: 'state', state: { ...mb.snapshot(), owners } });
		}
	}, STEP_MS);
}

const commands = {
	run: ({ nodes }) => run(nodes),
	value: ({ unit, space, address, value }) => mb.setValue(unit, space, address, value),
	fault: ({ unit, kind, params }) => (params ? mb.setFault(unit, kind, params) : mb.clearFault(unit, kind)),
	request: (req) => postMessage({ type: 'reply', id: req.id, values: mb.request(req) }),
};

globalThis.onmessage = async ({ data }) => {
	try {
		await commands[data.type](data);
	} catch (err) {
		if (data.type === 'request') postMessage({ type: 'reply', id: data.id, error: err.message });
		else log('error', err.message);
	}
};

postMessage({ type: 'ready', layout: mb.L });
