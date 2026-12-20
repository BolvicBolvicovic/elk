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

await test('plot.lanes: n equal bands, a gap apart, filling the area', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	const one = plot.lanes(1, 240);
	assert.deepEqual(plain(one), [{ top: 0, bottom: 240 }]);
	const four = plot.lanes(4, 392);
	assert.equal(four.length, 4);
	assert.equal(four[0].top, 0);
	assert.equal(four[3].bottom, 392);
	const h = four[0].bottom - four[0].top;
	for (let i = 1; i < 4; i++) {
		assert.equal(four[i].bottom - four[i].top, h);
		assert.ok(four[i].top - four[i - 1].bottom > 0, 'a gap between lanes');
	}
});

await test('plot.yrange: each lane scales to its own data', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	const small = plain(plot.yrange(0.2, 0.9, 3));
	const big = plain(plot.yrange(1000, 64000, 3));
	assert.ok(small.hi <= 2 && big.lo <= 1000 && big.hi >= 64000, 'bounds enclose the data');
	assert.ok(big.step > small.step * 100, 'a lane of big numbers is not squeezed by a lane of small ones');
	assert.deepEqual(plain(plot.yrange(5, 5, 3)).lo < 5, true, 'a flat line gets room either side');
	const none = plain(plot.yrange(null, null, 3));
	assert.ok(none.lo === 0 && none.hi >= 1, 'no data: 0 to 1');
});

await test('plot.toCsv: a time column and one named column per series, empty where a series has no sample', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	const a = { space: 'holding', pt: { address: 0, name: 'setpoint', unit: '°C' }, buf: [{ t: 1000, v: 40 }, { t: 2000, v: 41.5 }, { t: 3000, v: null }] };
	const b = { space: 'coil', pt: { address: 3, name: 'run, "main"' }, buf: [{ t: 2000, v: 1 }] };
	const text = plot.toCsv([a, b], -Infinity, Infinity, 1000);
	assert.equal(text, 'time_s,holding 0 setpoint (°C),"coil 3 run, ""main"""\r\n0.000,40,\r\n1.000,41.5,1\r\n2.000,,\r\n');
});

await test('plot.toCsv: only the samples inside the window, and a header alone when none', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	const a = { space: 'input', pt: { address: 1, name: 'flow' }, buf: [{ t: 1000, v: 1 }, { t: 2000, v: 2 }, { t: 3000, v: 3 }] };
	assert.equal(plot.toCsv([a], 1500, 2500, 0), 'time_s,input 1 flow\r\n2.000,2\r\n');
	assert.equal(plot.toCsv([a], 5000, 6000, 0), 'time_s,input 1 flow\r\n');
});

await test('plot.lanes: a collapsed lane is short and the others share the rest', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	const area = plot.areaFor(3, 1);
	const l = plain(plot.lanes(3, area, [false, true, false]));
	assert.equal(l[1].bottom - l[1].top, 22);
	assert.equal(l[0].bottom - l[0].top, l[2].bottom - l[2].top);
	assert.equal(l[2].bottom, area);
	assert.ok(plot.areaFor(3, 1) < plot.areaFor(3, 0), 'collapsing a lane shrinks the plot');
});

await test('plot.laneScale: auto fits the data, fixed and point range pin the bounds', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	const pt = { min: 0, max: 100 };
	const base = { pt, ymin: '', ymax: '' };
	assert.ok(plain(plot.laneScale({ ...base, ymode: 'auto' }, 3, 7, 3)).hi < 100);
	let r = plain(plot.laneScale({ ...base, ymode: 'fixed', ymin: '-5', ymax: '20' }, 3, 7, 3));
	assert.deepEqual([r.lo, r.hi], [-5, 20]);
	r = plain(plot.laneScale({ ...base, ymode: 'point' }, 3, 7, 3));
	assert.deepEqual([r.lo, r.hi], [0, 100]);
	r = plain(plot.laneScale({ pt: {}, ymode: 'point', ymin: '', ymax: '' }, 3, 7, 3));
	assert.ok(r.lo <= 3 && r.hi >= 7, 'no range on the point: back to auto');
	r = plain(plot.laneScale({ ...base, ymode: 'fixed', ymin: '9', ymax: '1' }, 3, 7, 3));
	assert.ok(r.lo <= 3 && r.hi >= 7, 'an empty fixed range: back to auto');
});

if (failed) {
	console.log(`${failed} web UI test${failed === 1 ? '' : 's'} failed`);
	process.exit(1);
}
console.log('web UI module tests passed');
