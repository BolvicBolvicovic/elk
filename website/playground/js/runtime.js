// The playground runtime, a module worker: owns the wasm library and one context, runs the nodes
// the page sends (Scheme configs, C and Python code), steps the servers and reports their state.
// User code may block or loop here without freezing the page; the page restarts the worker to stop.

import createMogbus from '../mogbus.mjs';
import { Mogbus } from './mogbus.js';

const STEP_MS = 10;
const SNAPSHOT_MS = 250;

const log = (level, text, node = null) => postMessage({ type: 'log', level, text, node });

const mb = new Mogbus(await createMogbus({
	print: (t) => log('info', t),
	printErr: (t) => log('warn', t),
}));

// How each language runs a node. Each returns nothing and throws an Error whose `line` (1-based,
// optional) points into the node's source.
const runners = {
	scheme: (node) => mb.loadConfig(node.source),
	c: () => { throw new Error('C nodes are not available yet'); },
	python: () => { throw new Error('Python nodes are not available yet'); },
};

let timer = 0;

function run(nodes) {
	clearInterval(timer);
	mb.destroy();
	mb.create();
	for (const node of nodes) {
		try {
			runners[node.lang](node);
		} catch (err) {
			postMessage({ type: 'error', node: node.id, text: err.message, line: err.line ?? lineOf(err.message) });
			return;
		}
	}
	log('info', `running ${nodes.length} node${nodes.length === 1 ? '' : 's'}`);
	let last = 0;
	timer = setInterval(() => {
		mb.m._wasm_step();
		const now = performance.now();
		if (now - last >= SNAPSHOT_MS) {
			last = now;
			postMessage({ type: 'state', state: mb.snapshot() });
		}
	}, STEP_MS);
}

// The config loader names the line in its messages ("line 3: ...").
function lineOf(text) {
	const m = /\bline (\d+)/.exec(text);
	return m ? Number(m[1]) : null;
}

const commands = {
	run: ({ nodes }) => run(nodes),
	value: ({ unit, space, address, value }) => mb.setValue(unit, space, address, value),
	fault: ({ unit, kind, params }) => (params ? mb.setFault(unit, kind, params) : mb.clearFault(unit, kind)),
	request: (req) => postMessage({ type: 'reply', id: req.id, values: mb.request(req) }),
};

globalThis.onmessage = ({ data }) => {
	try {
		commands[data.type](data);
	} catch (err) {
		if (data.type === 'request') postMessage({ type: 'reply', id: data.id, error: err.message });
		else log('error', err.message);
	}
};

postMessage({ type: 'ready', layout: mb.L });
