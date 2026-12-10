// The playground runtime, a module worker: owns the wasm library and one context, runs the nodes
// the page sends (Scheme configs, C and Python code), steps the servers and reports their state.
// User code may block or loop here without freezing the page; the page restarts the worker to stop.
// Every log line names where it comes from: the node whose code runs (its setup or tick, and what the
// library prints meanwhile), 'request' for the page's one-off requests, null for the runtime itself.

import createElk from '../elk.mjs';
import { Elk } from './elk.js';
import { runC } from './c.js';
import { loadPython } from './python.js';

const STEP_MS = 10;
const SNAPSHOT_MS = 250;
const TICK_MS = 1000;

let current = null;	// who runs now: a node id, 'request' or null
const log = (level, text, node = current) => postMessage({ type: 'log', level, text, node });

// Runs fn() as `who`: what it prints is logged as theirs, until its promise settles if it returns one.
function as(who, fn) {
	const was = current;
	current = who;
	let r;
	try {
		r = fn();
	} catch (err) {
		current = was;
		throw err;
	}
	if (!(r instanceof Promise)) {
		current = was;
		return r;
	}
	return r.finally(() => { current = was; });
}

// The clients the nodes open (a C node's elk_client_open, a Python elk.Client), drawn by the
// page with the node that runs them; one entry per node and endpoint.
let clients = new Map();
function clientOpened(transport, host, port) {
	if (typeof current !== 'number') return;
	clients.set(`${current} ${transport} ${host} ${port}`, { node: current, transport, host, port });
}

// stderr is a warning, except the library's own info and debug lines.
const stderr = (t) => log(/^\S+ \[(info|debug)\] /.test(t) ? 'info' : 'warn', t);

let mb = new Elk(await createElk({
	print: (t) => log('info', t),
	printErr: stderr,
}));

// How each language runs a node: it adds devices and servers to the context and may return a
// tick() to call every second. Errors are thrown; a compiler error carries the source `line`.
const runners = {
	scheme: (node) => mb.loadConfig(node.source),
	c: async (node) => {
		const exports = await runC(mb, node.source, (o) => {
			const c = mb.clientOptions(o);
			clientOpened(c.transport, c.host, c.port);
		});
		exports.setup(mb.ctx);
		return exports.tick;
	},
	python: (node) => python.run(node),
};

let timer = 0;
let paused = false;
let python = null;	// once a run had a Python node, every later run uses Pyodide's instance

async function run(nodes) {
	clearInterval(timer);
	paused = false;
	clients = new Map();
	if (!python && nodes.some((n) => n.lang === 'python')) {
		mb.destroy();
		log('info', 'loading Python (the first time downloads about 7 MB)');
		try {
			python = await loadPython(log, stderr, clientOpened);
		} catch (err) {
			postMessage({ type: 'error', node: nodes.find((n) => n.lang === 'python').id, text: `cannot load Python: ${err.message}`, line: null });
			return;
		}
		mb = new Elk(python.M);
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
			const tick = await as(node.id, () => runners[node.lang](node));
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
		if (paused) return;
		mb.m._wasm_step();
		const now = performance.now();
		if (now - lastTick >= TICK_MS) {
			lastTick = now;
			for (const t of ticks) {
				current = t.node.id;
				try {
					t.tick();
				} catch (err) {
					log('error', `${err.message} (in tick)`);
				}
				current = null;
			}
		}
		if (now - lastState >= SNAPSHOT_MS) {
			lastState = now;
			postMessage({ type: 'state', state: { ...mb.snapshot(), owners, clients: [...clients.values()] } });
		}
	}, STEP_MS);
}

const commands = {
	run: ({ nodes }) => run(nodes),
	pause: () => { paused = true; },
	resume: () => { paused = false; },
	value: ({ unit, space, address, value }) => mb.setValue(unit, space, address, value),
	fault: ({ unit, kind, params }) => (params ? mb.setFault(unit, kind, params) : mb.clearFault(unit, kind)),
	'endpoint-fault': ({ index, kind, params }) => (params ? mb.setEndpointFault(index, kind, params) : mb.clearEndpointFault(index, kind)),
	request: (req) => postMessage({ type: 'reply', id: req.id, values: mb.request(req) }),
};

globalThis.onmessage = async ({ data }) => {
	try {
		await as(data.type === 'request' ? 'request' : null, () => commands[data.type](data));
	} catch (err) {
		if (data.type === 'request') postMessage({ type: 'reply', id: data.id, error: err.message });
		else log('error', err.message, null);
	}
};

postMessage({ type: 'ready', layout: mb.L });
