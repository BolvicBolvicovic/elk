// Drives the playground runtime (website/playground/js/runtime.js) the way the page does, in a
// Node worker: runs every example, checks the state it reports, talks to the servers with the
// page's client, sets a value and a fault, and checks a config error names its line.
// Run by `make playground` after the module is copied next to the page.

import { Worker } from 'node:worker_threads';
import { fileURLToPath } from 'node:url';
import { examples } from '../../website/playground/js/examples.js';

const runtime = fileURLToPath(new URL('../../website/playground/js/runtime.js', import.meta.url));

// The browser worker globals (postMessage, onmessage) over node's parentPort.
const bootstrap = `
const { parentPort, workerData } = require('node:worker_threads');
globalThis.postMessage = (m) => parentPort.postMessage(m);
parentPort.on('message', (data) => globalThis.onmessage?.({ data }));
import(workerData);
`;

function start() {
	const w = new Worker(bootstrap, { eval: true, workerData: runtime });
	const waiters = [];
	const logs = [];
	w.on('message', (m) => {
		if (m.type === 'log') logs.push(m.text);
		const i = waiters.findIndex((x) => x.match(m));
		if (i >= 0) waiters.splice(i, 1)[0].resolve(m);
	});
	w.on('error', (e) => { console.error(e); process.exit(1); });
	const next = (match, ms = 5000) => new Promise((resolve, reject) => {
		waiters.push({ match, resolve });
		setTimeout(() => reject(new Error(`timeout waiting; log: ${logs.join(' | ')}`)), ms);
	});
	return { w, next, logs, send: (m) => w.postMessage(m) };
}

function check(ok, what) {
	console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
	if (!ok) process.exit(1);
}

let id = 0;
const request = async (rt, req) => {
	rt.send({ type: 'request', id: ++id, host: '127.0.0.1', unit: 1, count: 1, value: 0, ...req });
	return rt.next((m) => m.type === 'reply' && m.id === id);
};

for (const ex of examples) {
	const rt = start();
	await rt.next((m) => m.type === 'ready');
	rt.send({ type: 'run', nodes: ex.nodes.map((n, i) => ({ id: i, ...n })) });
	const first = await rt.next((m) => m.type === 'state' || m.type === 'error');
	const state = first.state;
	check(state && state.servers.length > 0 && state.devices.length > 0, `${ex.title}: servers and devices run${first.text ? ` (${first.text})` : ''}`);
	const server = state.servers[0];
	const dev = state.devices.find((d) => server.id === '' ? d.servers.length === 0 : d.servers.includes(server.id));
	const point = dev.points.find((p) => p.spaceName === 'holding');
	const reply = await request(rt, { mode: server.mode, port: server.port, unit: dev.unit, fc: 3, address: point.address });
	check(!reply.error && reply.values.length === 1, `${ex.title}: the page client reads ${server.mode} :${server.port} (${reply.error ?? reply.values})`);
	await rt.w.terminate();
}

{
	const rt = start();
	await rt.next((m) => m.type === 'ready');
	rt.send({ type: 'run', nodes: examples.find((e) => e.title === 'C device and client').nodes.map((n, i) => ({ id: i, ...n })) });
	await rt.next((m) => m.type === 'log' && /^setpoint 42, level \d+/.test(m.text), 4000);
	check(true, 'a C client node reads a C device node every second (tick)');
	rt.send({ type: 'run', nodes: [{ id: 7, lang: 'c', source: '#include <mogbus.h>\nvoid setup(mogbus_t* ctx)\n{\n\tmogbus_nothing(ctx);\n}\n' }] });
	const err = await rt.next((m) => m.type === 'error');
	check(err.node === 7 && err.line === 4 && /mogbus_nothing/.test(err.text), `a C compile error names its node and line (${err.text})`);
	await rt.w.terminate();
}

{
	const rt = start();
	await rt.next((m) => m.type === 'ready');
	rt.send({ type: 'run', nodes: [{ id: 1, lang: 'scheme', source: '(server (mode tcp) (port 1502))\n(device (unit-id 1)\n  (holding 0 (statik 1)))\n' }] });
	const err = await rt.next((m) => m.type === 'error');
	check(err.node === 1 && err.text.includes("'statik'"), `a config error names its node and the mistake (${err.text})`);

	rt.send({ type: 'run', nodes: [{ id: 2, lang: 'scheme', source: examples.find((e) => e.title === 'Pump station').nodes[0].source }] });
	await rt.next((m) => m.type === 'state');
	rt.send({ type: 'value', unit: 1, space: 3, address: 0, value: 7 });
	let reply = await request(rt, { mode: 'tcp', port: 1502, fc: 3, address: 0 });
	check(reply.values?.[0] === 7, 'a value set from the page is served');
	reply = await request(rt, { mode: 'tcp', port: 1502, fc: 6, address: 0, value: 9 });
	check(/exception 0x02/.test(reply.error), 'a point set from the host is host-owned: client writes are refused');
	reply = await request(rt, { mode: 'tcp', port: 1502, fc: 6, address: 1, value: 9 });
	const { state } = await rt.next((m) => m.type === 'state' && m.state.devices[0].points.find((p) => p.spaceName === 'holding' && p.address === 1)?.value === 9);
	check(!reply.error && state.servers[0].requests >= 3, 'a client write reaches the device and counts as traffic');
	rt.send({ type: 'fault', unit: 1, kind: 1, params: { percent: 100, delay_ms: 0, code: 0 } });
	reply = await request(rt, { mode: 'tcp', port: 1502, fc: 3, address: 0 });
	check(Boolean(reply.error), `a drop fault set from the page drops the reply (${reply.error})`);
	rt.send({ type: 'fault', unit: 1, kind: 1 });
	reply = await request(rt, { mode: 'tcp', port: 1502, fc: 3, address: 0 });
	check(!reply.error, 'clearing the fault restores replies');
	await rt.w.terminate();
}
console.log('playground runtime test passed');
