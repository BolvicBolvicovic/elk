// The playground runtime, a module worker: owns the wasm library and one context per node, runs the
// nodes the page sends (Scheme configs, C and Python code), steps the servers and reports their state.
// User code may block or loop here without freezing the page; the page restarts the worker to stop.
// Every log line names where it comes from: the node whose code runs (its setup or loop, and what the
// library prints meanwhile), 'request' for the page's one-off requests, null for the runtime itself.

import createElk from '../elk.mjs';
import { Elk } from './elk.js';
import { runC } from './c.js';
import { loadPython } from './python.js';

const STEP_MS = 10;
const SNAPSHOT_MS = 250;
const LOOP_MS = 1000;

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

// How each language runs a node. Before the run, setup() describes what the node adds (an
// elk_options_t in C, a BuildDesc in Python, a config in Scheme) and the runtime builds the node's own
// context from it. During the run, loop(ctx) is called every second with that context. Errors are
// thrown; a compiler error carries the source `line`. A runner returns its loop, if it has one.
const runners = {
	scheme: (node) => {
		mb.loadConfig(node.id, node.source);
	},
	c: async (node) => {
		const exports = await runC(mb, node.source, (o) => {
			const c = mb.clientOptions(o);
			clientOpened(c.transport, c.host, c.port);
		});
		const options = exports.setup?.();
		const h = options ? mb.build(node.id, options) : mb.create(node.id);
		return exports.loop && (() => exports.loop(h));
	},
	python: (node) => python.run(node, mb),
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
	mb.destroy();
	const loops = [];
	for (const node of nodes) {
		try {
			const loop = await as(node.id, () => runners[node.lang](node));
			if (loop) loops.push({ node, loop });
		} catch (err) {
			postMessage({ type: 'error', node: node.id, text: err.message, line: err.line ?? null });
			return;
		}
	}
	log('info', `running ${nodes.length} node${nodes.length === 1 ? '' : 's'}`);
	let lastState = 0;
	let lastLoop = performance.now();
	timer = setInterval(() => {
		if (paused) return;
		mb.m._wasm_step();
		const now = performance.now();
		if (now - lastLoop >= LOOP_MS) {
			lastLoop = now;
			for (const t of loops) {
				current = t.node.id;
				try {
					t.loop();
				} catch (err) {
					log('error', `${err.message} (in loop)`);
				}
				current = null;
			}
		}
		if (now - lastState >= SNAPSHOT_MS) {
			lastState = now;
			postMessage({ type: 'state', state: { ...mb.snapshot(), clients: [...clients.values()] } });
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
	// One request to the control API (the `--web` one) of the context that holds the device `unit`
	// (the first context without one): the reply is { status, body }.
	http: ({ id, method, path, body, unit }) => postMessage({ type: 'http-reply', id, ...mb.http(mb.controlOf(unit ?? null), method, path, body) }),
};

globalThis.onmessage = async ({ data }) => {
	try {
		await as(data.type === 'request' || data.type === 'http' ? 'request' : null, () => commands[data.type](data));
	} catch (err) {
		if (data.type === 'request') postMessage({ type: 'reply', id: data.id, error: err.message });
		else if (data.type === 'http') postMessage({ type: 'http-reply', id: data.id, error: err.message });
		else log('error', err.message, null);
	}
};

postMessage({ type: 'ready', layout: mb.L });
