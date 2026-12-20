// Drives the playground runtime (website/playground/js/runtime.js) the way the page does, in a
// Node worker: runs every example, checks the state it reports, talks to the servers with the
// page's client, sets a value and a fault, and checks a config error names its line.
// Run by `make playground` after the module is copied next to the page.

import { Worker } from 'node:worker_threads';
import vm from 'node:vm';
import fs from 'node:fs';
import { fileURLToPath } from 'node:url';
import { examples } from '../../website/playground/js/examples.js';

const runtime = fileURLToPath(new URL('../../website/playground/js/runtime.js', import.meta.url));

// The browser worker globals (postMessage, onmessage) over node's parentPort.
const bootstrap = `
const { parentPort, workerData } = require('node:worker_threads');
if (process.env.PYODIDE_DIR) globalThis.PYODIDE_URL = process.env.PYODIDE_DIR + '/pyodide.mjs';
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
	// Resolves with the next message that matches; register it before the action that causes it.
	const next = (match, ms = 30000) => new Promise((resolve, reject) => {
		const timer = setTimeout(() => reject(new Error(`timeout waiting; log: ${logs.join(' | ')}`)), ms);
		waiters.push({ match, resolve: (m) => { clearTimeout(timer); resolve(m); } });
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

// The page's `api` (js/api_worker.js) over a runtime worker, as main.js wires it.
const apiWorker = fs.readFileSync(new URL('../../website/playground/js/api_worker.js', import.meta.url), 'utf8');
function pageApi(rt) {
	const api = vm.runInNewContext(`${apiWorker}; api`);
	api.attach({ postMessage: (m) => rt.send(m) });
	rt.w.on('message', (m) => m.type === 'http-reply' && api.reply(m));
	return api;
}

// Python needs Pyodide: `make playground` installs it and sets PYODIDE_DIR.
const python = Boolean(process.env.PYODIDE_DIR);
if (!python) console.log('skip Python nodes (PYODIDE_DIR is not set; run through make playground)');

for (const ex of examples.filter((e) => python || e.nodes.every((n) => n.lang !== 'python'))) {
	const rt = start();
	await rt.next((m) => m.type === 'ready');
	rt.send({ type: 'run', nodes: ex.nodes.map((n, i) => ({ id: i, ...n })) });
	const first = await rt.next((m) => m.type === 'state' || m.type === 'error');
	const state = first.state;
	check(state && state.servers.length > 0 && state.devices.length > 0, `${ex.title}: servers and devices run${first.text ? ` (${first.text})` : ''}`);
	const server = state.servers[0];
	const dev = state.devices.find((d) => server.id === '' ? d.servers.length === 0 : d.servers.includes(server.id));
	const point = (await pageApi(rt).all(`/api/devices/${dev.unit}/points?space=holding&limit=200`, 'points'))[0];
	const reply = await request(rt, { transport: server.transport, port: server.port, unit: dev.unit, fc: 3, address: point.address });
	check(!reply.error && reply.values.length === 1, `${ex.title}: the page client reads ${server.transport} :${server.port} (${reply.error ?? reply.values})`);
	await rt.w.terminate();
}

{
	const rt = start();
	await rt.next((m) => m.type === 'ready');
	rt.send({ type: 'run', nodes: examples.find((e) => e.title === 'C device and client').nodes.map((n, i) => ({ id: i, ...n })) });
	await rt.next((m) => m.type === 'log' && /^setpoint 42, level \d+/.test(m.text), 4000);
	check(true, 'a C client node reads a C device node every second (loop)');
	const { state: owned } = await rt.next((m) => m.type === 'state');
	check(owned.owners[2] === 0, 'the state names the node that added each device');
	rt.send({ type: 'run', nodes: [{ id: 7, lang: 'c', source: '#include <elk.h>\nvoid loop(elk_t* ctx)\n{\n\telk_nothing(ctx);\n}\n' }] });
	const err = await rt.next((m) => m.type === 'error');
	check(err.node === 7 && err.line === 4 && /elk_nothing/.test(err.text), `a C compile error names its node and line (${err.text})`);
	await rt.w.terminate();
}

if (python) {
	const rt = start();
	await rt.next((m) => m.type === 'ready');
	rt.send({ type: 'run', nodes: examples.find((e) => e.title === 'Python device and client').nodes.map((n, i) => ({ id: i, ...n })) });
	await rt.next((m) => m.type === 'log' && /^setpoint 7, temperature \d+/.test(m.text));
	check(true, 'a Python client node reads a Python device node every second (loop)');
	const hooked = rt.next((m) => m.type === 'log' && m.text === 'a client wrote [11] to holding 0');
	const reply = await request(rt, { transport: 'tcp', port: 1520, unit: 3, fc: 6, address: 0, value: 11 });
	await hooked;
	check(!reply.error, 'a Python written hook runs on a client write');
	const cNode = '#include <elk.h>\n'
		+ 'static const char* const ids[] = { "c" };\n'
		+ 'static const elk_device_t devices[] = { { .name = "dev-5", .ids = { ELK_MODBUS_UNIT(5) }, .endpoints = ids, .endpoint_count = 1 } };\n'
		+ 'static const elk_endpoint_t servers[] = { { .name = "c", .link.tcp.address = "127.0.0.1", .link.tcp.port = 1532 } };\n'
		+ 'static const elk_options_t options = { .devices = devices, .device_count = 1, .endpoints = servers, .endpoint_count = 1 };\n'
		+ 'const elk_options_t* setup(void)\n{\n\treturn &options;\n}\n';
	rt.send({ type: 'run', nodes: [
		{ id: 8, lang: 'scheme', source: '(endpoint "s" (port 1530))\n(device "dev-4" (id (modbus 4)) (endpoints "s") (point "h" (id (modbus (holding 0))) (static 5)))' },
		{ id: 9, lang: 'c', source: cNode },
		{ id: 10, lang: 'python', source: 'import elk\n\ndef setup():\n    return elk.BuildDesc(devices=[elk.BuildDevice(name="dev-6", ids=6, endpoints=["p"])], endpoints=[elk.EndpointOptions(name="p", port=1533)])\n' },
	] });
	const { state: built } = await rt.next((m) => m.type === 'state' && m.state.servers.length === 3);
	check(built.owners[4] === 8 && built.owners[5] === 9 && built.owners[6] === 10
	      && built.servers.map((x) => x.port).join() === '1530,1532,1533',
	      'Scheme, C and Python nodes each build their own context from their description');
	rt.send({ type: 'endpoint-fault', index: 2, kind: 1, params: { percent: 100 } });
	const { state: second } = await rt.next((m) => m.type === 'state' && m.state.servers[2]?.faults?.some((f) => f.name === 'drop'));
	check(second.servers[0].faults.length === 0, 'an endpoint fault goes to the server of the numbered node');
	rt.send({ type: 'run', nodes: [{ id: 11, lang: 'python', source: 'import elk\n\ndef setup():\n    return elk.BuildDesc(devises=[])\n' }] });
	const err = await rt.next((m) => m.type === 'error');
	check(err.node === 11 && err.line === 4 && /devises/.test(err.text), `a Python error names its node and line (${err.text})`);
	await rt.w.terminate();
}

{
	const rt = start();
	await rt.next((m) => m.type === 'ready');
	rt.send({ type: 'run', nodes: [{ id: 1, lang: 'scheme', source: '(endpoint "x" (port 1502))\n(device "dev-1" (id (modbus 1))\n  (point "h" (id (modbus (holding 0))) (statik 1) unreadable unwritable))\n' }] });
	const err = await rt.next((m) => m.type === 'error');
	check(err.node === 1 && err.line === 3 && err.text.includes("'statik'"), `a config error names its node, line and the mistake (${err.text})`);

	rt.send({ type: 'run', nodes: [{ id: 2, lang: 'scheme', source: examples.find((e) => e.title === 'Pump station').nodes[0].source }] });
	await rt.next((m) => m.type === 'state');
	const api = pageApi(rt);
	// What the page's poller reads for a plotted point (poll.js: one raw read of the register): the ramp of
	// `flow` moves by itself, so two reads a moment apart differ and a plotted series gets samples.
	const read = async () => (await api.call('GET', '/api/devices/1/holding/1?count=1')).values[0];
	const before = await read();
	await new Promise((r) => setTimeout(r, 2500));
	check((await read()) !== before, 'a ramp point read through the API moves, so a plotted series gets samples');
	await api.call('PUT', '/api/devices/1/holding/0/value', { value: 7 });
	let reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 0 });
	check(reply.values?.[0] === 7, 'a value set from the page is served');
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 6, address: 0, value: 9 });
	check(/exception 0x02/.test(reply.error), 'a point set from the host is host-owned: client writes are refused');
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 6, address: 1, value: 9 });
	const { state } = await rt.next((m) => m.type === 'state' && m.state.servers[0].requests >= 3);
	check(!reply.error && (await api.call('GET', '/api/devices/1/holding/1?count=1')).values[0] === 9, 'a client write reaches the device and counts as traffic');
	// The add and remove forms of the device panel (manage.js) use these routes.
	await api.call('POST', '/api/devices', { unit: 9, name: 'added' });
	await api.call('POST', '/api/devices/9/points', { name: 'level', type: 'u16', space: 'holding', address: 3, value: 5 });
	check((await api.call('GET', '/api/devices/9/points?space=holding')).points[0].name === 'level', 'a device and a point added through the API are listed by it');
	await api.call('POST', '/api/devices/9/functions', { name: 'hello', code: 65, cases: '(on (modbus "01") (reply "AA"))' });
	check((await api.call('GET', '/api/devices/9/functions')).functions.some((f) => f.name === 'hello'), 'a function added through the API is listed');
	await api.call('DELETE', '/api/devices/9/functions/hello');
	await api.call('DELETE', '/api/devices/9/points/level');
	await api.call('DELETE', '/api/devices/9');
	let gone = '';
	await api.call('GET', '/api/devices/9/points?space=holding').catch((e) => { gone = e.message; });
	check(/9/.test(gone), `the removed device is gone (${gone})`);
	// Faults are set and cleared through the control API, as the Faults card of the device panel does.
	await api.call('PUT', '/api/devices/1/faults/drop', { percent: 100 });
	check((await api.call('GET', '/api/devices/1/faults')).faults.some((f) => f.kind === 'drop'), 'a fault set through the API is listed by it');
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 0 });
	check(Boolean(reply.error), `a drop fault set from the page drops the reply (${reply.error})`);
	await api.call('DELETE', '/api/devices/1/faults/drop');
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 0 });
	check(!reply.error, 'clearing the fault restores replies');
	await api.call('PUT', '/api/devices/1/faults/corrupt', { percent: 100, mode: 'register' });
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 0 });
	check(!reply.error && reply.values?.[0] !== 7, `a corrupt-register fault flips the value (${reply.error ?? reply.values})`);
	await api.call('DELETE', '/api/devices/1/faults/corrupt');
	await api.call('PUT', '/api/devices/1/faults/disconnect', { percent: 100 });
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 0 });
	check(Boolean(reply.error), `a disconnect fault set from the page closes the connection (${reply.error})`);
	await api.call('DELETE', '/api/devices/1/faults/disconnect');
	// The control API of the context, over the virtual network (the same routes as `--web`).
	rt.send({ type: 'http', id: ++id, method: 'GET', path: '/api/devices' });
	let http = await rt.next((m) => m.type === 'http-reply' && m.id === id);
	check(http.status === 200 && JSON.parse(http.body).some((d) => d.unit === 1), `GET /api/devices answers over the virtual network (${http.error ?? http.status})`);
	rt.send({ type: 'http', id: ++id, method: 'PUT', path: '/api/devices/1/holding/1/value', body: { value: 33 } });
	http = await rt.next((m) => m.type === 'http-reply' && m.id === id);
	check(http.status === 200, `PUT .../value writes through the control API (${http.error ?? http.body})`);
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 1 });
	check(reply.values?.[0] === 33, 'a value set through the control API is served');
	rt.send({ type: 'http', id: ++id, method: 'GET', path: '/api/nope' });
	http = await rt.next((m) => m.type === 'http-reply' && m.id === id);
	check(http.status === 404, 'an unknown route is a 404 reply, not an exception');
	const listed = await api.call('GET', '/api/devices');
	check(listed.some((d) => d.unit === 1), 'api.call lists the devices of the nodes');
	const holding = await api.all('/api/devices/1/points?space=holding&limit=1', 'points');
	check(holding.length >= 2 && holding[0].address === 0, 'api.all pages through the points of a device');
	await api.call('PUT', '/api/devices/1/holding/1/value', { value: 21 });
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 1 });
	check(reply.values?.[0] === 21, 'a write through api.call is served');
	let apiError = '';
	await api.call('GET', '/api/devices/99/points?space=holding').catch((e) => { apiError = e.message; });
	check(/99/.test(apiError), `an unknown unit rejects api.call (${apiError})`);
	const { state: shown } = await rt.next((m) => m.type === 'state');
	check(shown.servers.every((s) => s.id !== 'playground-api') && shown.devices.every((d) => !d.servers.includes('playground-api')),
	      'the control endpoint is not drawn');
	// An endpoint fault belongs to the server, not to one of its devices.
	rt.send({ type: 'endpoint-fault', index: 0, kind: 1, params: { percent: 100 } });
	const { state: faulted } = await rt.next((m) => m.type === 'state' && m.state.servers[0].faults?.some((f) => f.name === 'drop'));
	check(faulted.servers[0].faults.length === 1 && faulted.servers[0].faults[0].percent === 100,
	      'an endpoint fault set from the page is listed on the server');
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 0 });
	check(Boolean(reply.error), `an endpoint drop fault drops the reply (${reply.error})`);
	rt.send({ type: 'endpoint-fault', index: 0, kind: 1 });
	reply = await request(rt, { transport: 'tcp', port: 1502, fc: 3, address: 0 });
	check(!reply.error && reply.values?.[0] === 7, 'clearing the endpoint fault restores replies');
	// A scheduled fault has no percent: the chips say "scheduled", as the web UI's do.
	rt.send({ type: 'run', nodes: [{ id: 3, lang: 'scheme', source: '(endpoint "s" (port 1531) (fault (kind drop) (schedule (step (after-ms 60000) (count 1)))))\n(device "dev-1" (id (modbus 1)) (endpoints "s") (fault (kind delay) (delay-ms 5) (schedule (step (after-ms 60000) (count 1))))\n  (point "h" (id (modbus (holding 0)))))\n' }] });
	const { state: sched } = await rt.next((m) => m.type === 'state' && m.state.servers[0]?.port === 1531);
	const ef = sched.servers[0].faults.find((f) => f.name === 'drop');
	check(ef?.scheduled === true && ef.percent === 0, 'a scheduled endpoint fault is listed as scheduled');
	const df = sched.devices[0].faults.find((f) => f.name === 'delay');
	check(df?.scheduled === true, 'a scheduled device fault is listed as scheduled');
	await rt.w.terminate();
}
console.log('playground runtime test passed');
