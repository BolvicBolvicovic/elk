// Tests of the modules shared by `--web` and the playground (src/webui/js/), run in Node through
// harness.mjs. Run by `make tests WHAT=webui`.

import assert from 'node:assert/strict';
import { load } from './harness.mjs';

// What a module returned as plain data: an array made inside the vm context has another Array
// prototype, which assert.deepStrictEqual would report as a difference.
const plain = (x) => JSON.parse(JSON.stringify(x));

let failed = 0;
function test(what, fn) {
	return Promise.resolve().then(fn).then(
		() => console.log(`ok   ${what}`),
		(err) => { failed++; console.log(`FAIL ${what}\n     ${err.message}`); },
	);
}

// A fetch over canned answers: replies[i] = { status, json } for the i-th call; `calls` records the requests.
function fakeFetch(replies) {
	const calls = [];
	const fetch = async (path, init) => {
		calls.push({ path, init });
		const r = replies[calls.length - 1];
		return { ok: r.status >= 200 && r.status < 300, status: r.status, json: async () => { if (r.json === undefined) throw new Error('no JSON'); return r.json; } };
	};
	return { fetch, calls };
}

await test('codec.decode: one register as every integer type, and a bit', () => {
	const { codec } = load(['codec']);
	assert.equal(codec.decode({ type: 'u16' }, [65535]), '65535');
	assert.equal(codec.decode({ type: 's16' }, [65535]), '-1');
	assert.equal(codec.decode({ type: 'bit' }, [1]), '1');
	assert.equal(codec.decode({ type: 'bit' }, [0]), '0');
});

await test('codec.decode: two registers honour the word and the byte order', () => {
	const { codec } = load(['codec']);
	assert.equal(codec.decode({ type: 'u32' }, [1, 2]), '65538');
	assert.equal(codec.decode({ type: 'u32', word_order: 'low-first' }, [2, 1]), '65538');
	assert.equal(codec.decode({ type: 'u16', byte_order: 'little' }, [0x0100]), '1');
	assert.equal(codec.decode({ type: 'float32' }, [0x3fc0, 0x0000]), '1.5');
});

await test('codec.decode: a string drops its padding and shows unprintable bytes as ?', () => {
	const { codec } = load(['codec']);
	assert.equal(codec.decode({ type: 'string' }, [0x6869, 0x2000]), 'hi');
	assert.equal(codec.decode({ type: 'string' }, [0x6801, 0x0000]), 'h?');
});

await test('api.all: follows `next` until it is null and concatenates the pages', async () => {
	const { fetch, calls } = fakeFetch([
		{ status: 200, json: { points: [1, 2], next: 2 } },
		{ status: 200, json: { points: [3], next: null } },
	]);
	const { api } = load(['api'], { fetch });
	assert.deepEqual(plain(await api.all('/api/devices/1/points?space=holding', 'points')), [1, 2, 3]);
	assert.deepEqual(calls.map((c) => c.path), ['/api/devices/1/points?space=holding&from=0', '/api/devices/1/points?space=holding&from=2']);
});

await test('api.all: starts the query string when the path has none', async () => {
	const { fetch, calls } = fakeFetch([{ status: 200, json: { devices: [], next: null } }]);
	const { api } = load(['api'], { fetch });
	assert.deepEqual(plain(await api.all('/api/devices', 'devices')), []);
	assert.equal(calls[0].path, '/api/devices?from=0');
});

await test('api.call: sends JSON, and a non-2xx answer rejects with the server message', async () => {
	const { fetch, calls } = fakeFetch([{ status: 200, json: { ok: true } }, { status: 422, json: { error: 'no such point' } }, { status: 500 }]);
	const { api } = load(['api'], { fetch });
	assert.deepEqual(plain(await api.call('PUT', '/api/x', { value: 3 })), { ok: true });
	assert.equal(calls[0].init.body, '{"value":3}');
	assert.equal(calls[0].init.headers['Content-Type'], 'application/json');
	await assert.rejects(api.call('PUT', '/api/x', {}), /no such point/);
	await assert.rejects(api.call('GET', '/api/x'), /HTTP 500/);
});

await test('dom.el and dom.say build elements with text only (never markup)', () => {
	const { dom, document } = load(['dom']);
	const e = dom.el('b', '<i>x</i>', 'k');
	assert.equal(e.textContent, '<i>x</i>');
	assert.equal(e.className, 'k');
	assert.equal(e.children.length, 0);
	const out = document.element('out');
	dom.say('out', 'done', false);
	assert.equal(out.textContent, 'done');
	assert.equal(out.className, 'good');
});

if (failed) {
	console.log(`${failed} web UI test${failed === 1 ? '' : 's'} failed`);
	process.exit(1);
}
console.log('web UI module tests passed');
