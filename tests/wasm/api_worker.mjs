// The page's control API client (website/playground/js/api_worker.js) against a fake worker, and the
// worker side of it (Elk.apiCall: which context a request goes to, and how the lists are joined)
// against fake contexts: no wasm needed. Run by `make playground`.

import vm from 'node:vm';
import fs from 'node:fs';
import { Elk, CONTROL } from '../../website/playground/js/elk.js';

function check(ok, what) {
	console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
	if (!ok) process.exit(1);
}

const source = fs.readFileSync(new URL('../../website/playground/js/api_worker.js', import.meta.url), 'utf8');

// A fresh `api` with a worker that records what it is sent; answer(i, reply) replies to the i-th request.
function page() {
	const api = vm.runInNewContext(`${source}; api`);
	const sent = [];
	const worker = { postMessage: (m) => sent.push(m) };
	api.attach(worker);
	return { api, sent, worker, answer: (i, r) => api.reply({ type: 'http-reply', id: sent[i].id, ...r }) };
}

const outcome = (p) => p.then((v) => ({ v }), (e) => ({ e: e.message }));
const plain = (x) => JSON.parse(JSON.stringify(x));

{
	const t = page();
	const p = t.api.call('PUT', '/api/devices/1/holding/0/value', { value: 3 });
	check(t.sent.length === 1 && t.sent[0].type === 'http' && t.sent[0].method === 'PUT' && t.sent[0].body.value === 3,
	      'call posts one http message with the method, path and body');
	t.answer(0, { status: 200, body: '{"ok":true}' });
	check(plain(await p).ok === true, 'a 200 reply resolves with the parsed JSON');

	const bad = outcome(t.api.call('GET', '/api/devices/9/points'));
	t.answer(1, { status: 404, body: '{"error":"no such device"}' });
	check((await bad).e === 'no such device', 'a non-2xx reply rejects with the server message');
	const bare = outcome(t.api.call('GET', '/x'));
	t.answer(2, { status: 500, body: '' });
	check((await bare).e === 'HTTP 500', 'a non-2xx reply without a message says its status');
	const lost = outcome(t.api.call('GET', '/x'));
	t.answer(3, { error: 'no answer from the control API of port 9' });
	check((await lost).e === 'no answer from the control API of port 9', 'an error reply rejects with its text');
	t.api.reply({ id: 99, status: 200, body: '{}' });
	check(true, 'a reply nobody waits for is ignored');
}

{
	const t = page();
	const p = t.api.all('/api/devices/1/points?space=holding&limit=2', 'points');
	t.answer(0, { status: 200, body: '{"points":[1,2],"next":2}' });
	await new Promise((r) => setImmediate(r));
	check(t.sent[0].path === '/api/devices/1/points?space=holding&limit=2&from=0' && t.sent[1].path.endsWith('&from=2'),
	      'all asks for the next page with from=');
	t.answer(1, { status: 200, body: '{"points":[3],"next":null}' });
	check(plain(await p).join() === '1,2,3', 'all concatenates the pages');
}

{
	const t = page();
	const p = outcome(t.api.call('GET', '/api/devices'));
	t.api.attach({ postMessage() {} });
	check((await p).e === 'the runtime restarted', 'a call waiting for a replaced worker rejects');
	const none = vm.runInNewContext(`${source}; api`);
	check((await outcome(none.call('GET', '/api/devices'))).e === 'the runtime is not running', 'a call before any worker rejects');
}

// Elk.apiCall over two fake contexts: unit 1 in context 1 (port 11), units 5 and 6 in context 2 (port 22).
{
	const elk = Object.create(Elk.prototype);
	const units = { 1: [1], 2: [5, 6] };
	const calls = [];
	elk.contexts = [{ h: 1, port: 11 }, { h: 2, port: 22 }];
	elk.deviceNames = (h) => units[h].map((u) => `d${u}`);
	elk.unitOf = (h, d) => Number(d.slice(1));
	const lists = {
		11: { '/api/devices': [{ unit: 1 }], '/api/endpoints': [{ name: 'a' }, { name: CONTROL }], '/api/remotes': [] },
		22: { '/api/devices': [{ unit: 5 }, { unit: 6 }], '/api/endpoints': [{ name: CONTROL }], '/api/remotes': [{ name: 'r' }] },
	};
	elk.http = (c, method, path, body) => {
		calls.push({ port: c.port, method, path, body });
		return lists[c.port][path] ? { status: 200, body: JSON.stringify(lists[c.port][path]) } : { status: 200, body: '{}' };
	};

	elk.apiCall('GET', '/api/devices/6/points?space=holding');
	check(calls.at(-1).port === 22, 'a device route goes to the context that holds the unit');
	elk.apiCall('PUT', '/api/devices/1/holding/0/value', { value: 1 });
	check(calls.at(-1).port === 11 && calls.at(-1).body.value === 1, 'a write goes to its context, body included');
	const missing = elk.apiCall('GET', '/api/devices/9');
	check(missing.status === 404 && /unit id 9/.test(JSON.parse(missing.body).error), 'an unknown unit is a 404');
	const devices = JSON.parse(elk.apiCall('GET', '/api/devices').body);
	check(devices.map((d) => d.unit).join() === '1,5,6', 'the device lists of the contexts are joined, in node order');
	const endpoints = JSON.parse(elk.apiCall('GET', '/api/endpoints').body);
	check(endpoints.map((e) => e.name).join() === 'a', 'the joined endpoint list leaves out the control endpoints');
	check(JSON.parse(elk.apiCall('GET', '/api/remotes').body).length === 1, 'the remote lists are joined');
	elk.apiCall('POST', '/api/devices', { unit: 7 });
	check(calls.at(-1).port === 11 && calls.at(-1).method === 'POST', 'any other route goes to the first context');
	lists[22]['/api/devices'] = null;
	elk.http = (c, method, path) => (c.port === 22 ? { status: 500, body: '{"error":"x"}' } : { status: 200, body: '[]' });
	check(elk.apiCall('GET', '/api/devices').status === 500, 'a failing context fails the joined list');
}
console.log('api_worker test passed');
