// Tests of the modules shared by `--web` and the playground (src/webui/js/), run in Node through
// harness.mjs. Run by `make tests WHAT=webui`.

import assert from 'node:assert/strict';
import fs from 'node:fs';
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

// A table.js on screen over a fake API: two holding points (the second pinned), the value of the first shown.
async function pinTable(replies) {
	const { fetch, calls } = fakeFetch(structuredClone(replies));	// the table sets `pinned` on what it was given
	const m = load(['dom', 'api', 'codec', 'session', 'table'], { fetch });
	for (const id of ['prev', 'next', 'range', 'message']) m.document.element(id);
	m.document.element('points', 'tbody');
	m.document.element('ptable', 'table');
	let refreshed = 0;
	m.table.init({ plotted: () => false, togglePlot() {}, pick() {}, refresh: () => { refreshed++; } });
	m.session.unit = 1;
	await m.table.load();
	return { ...m, calls, refreshes: () => refreshed };
}
const pts = { status: 200, json: { points: [
	{ address: 0, type: 'u16', kind: 'static', registers: 1, pinned: false },
	{ address: 1, type: 'u16', kind: 'ramp', registers: 1, pinned: true },
	{ address: 2, type: 'string', kind: 'static', registers: 2, pinned: false },
], next: null } };

await test('table: Pin is offered on a free point, Release on a pinned one, and strings have neither', async () => {
	const t = await pinTable([pts]);
	const [free, pinned, text] = t.table.rows();
	assert.deepEqual([free.pin.disabled, free.rel.disabled, free.chip.hidden], [false, true, true]);
	assert.deepEqual([pinned.pin.disabled, pinned.rel.disabled, pinned.chip.hidden], [true, false, false]);
	assert.equal(text.pin.parentNode, null, 'no buttons for a string point');
});

await test('table: Pin sends the value on screen, Release sends DELETE, and the buttons follow', async () => {
	const t = await pinTable([pts, { status: 200, json: {} }, { status: 200, json: {} }]);
	const [free, pinned] = t.table.rows();
	t.table.showValue(free, '42', [42]);
	free.pin.fire('click');
	await new Promise((r) => setImmediate(r));
	assert.equal(t.calls[1].init.method, 'PUT');
	assert.equal(t.calls[1].path, '/api/devices/1/holding/0/value');
	assert.equal(t.calls[1].init.body, '{"value":42}');
	assert.deepEqual([free.pin.disabled, free.rel.disabled, free.chip.hidden], [true, false, false]);
	pinned.rel.fire('click');
	await new Promise((r) => setImmediate(r));
	assert.equal(t.calls[2].init.method, 'DELETE');
	assert.equal(t.calls[2].path, '/api/devices/1/holding/1/value');
	assert.deepEqual([pinned.pin.disabled, pinned.rel.disabled], [false, true]);
	assert.equal(t.refreshes(), 3, 'a refresh after the list and after each change');
});

await test('table: a refused pin leaves the buttons alone and says why; no value yet is not sent', async () => {
	const t = await pinTable([pts, { status: 422, json: { error: 'a machine drives the point' } }]);
	const [free] = t.table.rows();
	free.pin.fire('click');
	assert.equal(t.calls.length, 1, 'nothing is sent before a value is shown');
	assert.match(t.document.ids.get('message').textContent, /No value/);
	t.table.showValue(free, '5', [5]);
	free.pin.fire('click');
	await new Promise((r) => setImmediate(r));
	assert.match(t.document.ids.get('message').textContent, /a machine drives the point/);
	assert.equal(free.pin.disabled, false);
});

await test('table.setPinned: a write made elsewhere pins the point on screen', async () => {
	const t = await pinTable([pts]);
	t.table.setPinned(0, true);
	const [free] = t.table.rows();
	assert.deepEqual([free.pin.disabled, free.rel.disabled, free.chip.hidden], [true, false, false]);
});

// A clock the test advances by hand.
function fakeClock() {
	let t = 0;
	const timers = [];
	return {
		now: () => t,
		setTimeout: (fn, ms) => timers.push({ at: t + ms, fn }),
		advance(ms) {
			t += ms;
			for (const due of timers.filter((x) => x.at <= t)) { timers.splice(timers.indexOf(due), 1); due.fn(); }
		},
	};
}
const tick = () => new Promise((r) => setImmediate(r));

await test('slider.bounds: the point range, else the type limits, else a span to edit', () => {
	const { slider } = load(['dom', 'api', 'session', 'slider']);
	assert.deepEqual(plain(slider.bounds({ type: 'u16' })), { min: 0, max: 65535, step: 1, editable: false });
	assert.deepEqual(plain(slider.bounds({ type: 's16' })), { min: -32768, max: 32767, step: 1, editable: false });
	assert.equal(slider.bounds({ type: 'u16', min: 10, max: 90 }).min, 10);
	assert.equal(slider.bounds({ type: 'bit' }).max, 1);
	assert.equal(slider.bounds({ type: 'float32' }).editable, true);
	assert.equal(slider.bounds({ type: 'float32', min: 0, max: 50 }).editable, false);
	assert.equal(slider.bounds({ type: 'u32' }).editable, true);
	assert.equal(slider.bounds({ type: 'string' }), null);
	assert.equal(slider.bounds({ type: 'u16', min: 5, max: 5 }).max, 65535, 'an empty range is ignored');
});

await test('slider.throttled: one in flight, calls a gap apart, only the latest value kept', async () => {
	const { slider } = load(['dom', 'api', 'session', 'slider']);
	const clock = fakeClock();
	const sent = [];
	const releases = [];
	const w = slider.throttled((v) => { sent.push(v); return new Promise((r) => releases.push(r)); }, 100, clock);
	w.push(1);
	w.push(2);
	w.push(3);
	assert.deepEqual(sent, [1], 'the first goes at once, the rest wait');
	releases[0]();
	await tick();
	assert.deepEqual(sent, [1], 'finished, but the gap has not passed');
	clock.advance(99);
	assert.deepEqual(sent, [1]);
	clock.advance(1);
	assert.deepEqual(sent, [1, 3], 'the latest value only: 2 was dropped');
	w.push(4);
	assert.deepEqual(sent, [1, 3], 'one in flight at most');
	releases[1]();
	await tick();
	clock.advance(100);
	assert.deepEqual(sent, [1, 3, 4]);
});

await test('slider.throttled: a failed send does not stop the next, and cancel drops the waiting value', async () => {
	const { slider } = load(['dom', 'api', 'session', 'slider']);
	const clock = fakeClock();
	const sent = [];
	const w = slider.throttled((v) => { sent.push(v); return Promise.reject(new Error('x')); }, 100, clock);
	w.push(1);
	w.push(2);
	await tick();
	w.cancel();
	clock.advance(500);
	assert.deepEqual(sent, [1]);
	w.push(3);
	assert.deepEqual(sent, [1, 3], 'after the failure and the gap, a new value goes');
});

await test('slider: the slider follows the point at the address and writes the value', async () => {
	const { fetch, calls } = fakeFetch([{ status: 200, json: {} }, { status: 200, json: {} }]);
	const m = load(['dom', 'api', 'session', 'writer', 'slider'], { fetch });
	for (const id of ['addr', 'val', 'raw', 'setval', 'setraw', 'werr', 'smin', 'smax', 'slide_val', 'slide_rel', 'pre_go', 'pre_kind', 'pre_amp', 'pre_period', 'pre_dur']) m.document.element(id, 'input');
	m.document.element('slide', 'input');
	m.document.element('slide_row');
	m.document.element('pre_row');
	m.document.element('span_row');
	const pinned = [];
	m.slider.init({ pinned: (a, on) => pinned.push([a, on]), point: (a) => (a === 3 ? { address: 3, type: 'u16', min: 0, max: 200 } : null) });
	m.writer.init({ refresh() {}, pinned() {}, follow: m.slider.follow });
	m.session.unit = 1;
	m.writer.pick(3);
	assert.equal(m.document.ids.get('slide_row').hidden, false);
	assert.equal(m.document.ids.get('slide').max, 200);
	const slide = m.document.ids.get('slide');
	slide.value = '150';
	slide.fire('input');
	await tick();
	assert.equal(calls[0].path, '/api/devices/1/holding/3/value');
	assert.equal(calls[0].init.body, '{"value":150}');
	assert.deepEqual(pinned, [[3, true]]);
	m.document.ids.get('addr').value = '4';
	m.document.ids.get('addr').fire('change');
	assert.equal(m.document.ids.get('slide_row').hidden, true, 'no numeric point at 4: no slider');
});

await test('slider.shape: step, ramp and sine around a centre, held inside the bounds', () => {
	const { slider } = load(['dom', 'api', 'session', 'slider']);
	const at = (kind, t, amp = 10) => slider.shape(kind, 50, amp, 10, t, 0, 100);
	assert.deepEqual([at('step', 0), at('step', 4.9), at('step', 5), at('step', 9.9), at('step', 10)], [60, 60, 40, 40, 60]);
	assert.deepEqual([at('ramp', 0), at('ramp', 5), at('ramp', 10)], [40, 50, 40]);
	assert.ok(Math.abs(at('sine', 0) - 50) < 1e-9 && Math.abs(at('sine', 2.5) - 60) < 1e-9 && Math.abs(at('sine', 7.5) - 40) < 1e-9);
	assert.equal(at('step', 0, 80), 100, 'clamped to the top');
	assert.equal(at('step', 5, 80), 0, 'clamped to the bottom');
});

await test('slider.preset: pushes a value every gap, stops after the duration and on stop, and says so once', () => {
	const { slider } = load(['dom', 'api', 'session', 'slider']);
	const clock = fakeClock();
	const pushed = [];
	let ended = 0;
	slider.preset({ kind: 'ramp', centre: 50, amp: 10, period: 1, duration: 0.5, min: 0, max: 100 }, (v) => pushed.push(v), clock, () => ended++);
	assert.deepEqual(pushed, [40], 'the first value at once');
	for (let i = 0; i < 10; i++) clock.advance(100);
	assert.equal(pushed.length, 6, 'values at 0, 100, ... 500 ms; nothing after the duration');
	assert.equal(ended, 1);
	assert.ok(pushed.every((v, i) => i === 0 || v > pushed[i - 1]), 'the ramp rises within the period');
	const again = [];
	let endedAgain = 0;
	const p = slider.preset({ kind: 'sine', centre: 0, amp: 5, period: 2, duration: 0, min: -5, max: 5 }, (v) => again.push(v), clock, () => endedAgain++);
	clock.advance(100);
	clock.advance(100);
	p.stop();
	p.stop();
	clock.advance(500);
	assert.equal(again.length, 3);
	assert.equal(endedAgain, 1);
});

await test('slider: Play moves the slider and writes; Stop, or leaving the device, ends it', async () => {
	const { fetch, calls } = fakeFetch(Array.from({ length: 10 }, () => ({ status: 200, json: {} })));
	const m = load(['dom', 'api', 'session', 'writer', 'slider'], { fetch });
	for (const id of ['addr', 'val', 'raw', 'setval', 'setraw', 'werr', 'smin', 'smax', 'slide_val', 'slide_rel', 'pre_go', 'pre_kind', 'pre_amp', 'pre_period', 'pre_dur']) m.document.element(id, 'input');
	m.document.element('slide', 'input');
	m.document.element('slide_row');
	m.document.element('pre_row');
	m.document.element('span_row');
	m.slider.init({ pinned() {}, point: () => ({ address: 0, type: 'u16', min: 0, max: 100 }), value: () => 50 });
	m.writer.init({ refresh() {}, pinned() {}, follow: m.slider.follow });
	m.session.unit = 1;
	m.writer.pick(0);
	const ids = m.document.ids;
	assert.equal(ids.get('slide').value, '50', 'the slider starts at the value shown');
	ids.get('pre_kind').value = 'ramp';
	ids.get('pre_amp').value = '10';
	ids.get('pre_period').value = '10';
	ids.get('pre_dur').value = '30';
	ids.get('pre_go').fire('click');
	assert.equal(ids.get('pre_go').textContent, 'Stop');
	await tick();
	assert.equal(calls[0].init.body, '{"value":40}');
	ids.get('pre_go').fire('click');
	assert.equal(ids.get('pre_go').textContent, 'Play');
	ids.get('pre_go').fire('click');
	m.slider.reset();
	assert.equal(ids.get('pre_go').textContent, 'Play', 'leaving the device stops it');
	assert.equal(ids.get('pre_row').hidden, true);
});

await test('overview: a device card has an Open button and opens its page on a click', async () => {
	const answers = {
		'/api/devices': [{ unit: 7, name: 'pump', points: { coil: 0, discrete: 0, input: 0, holding: 1 } }],
		'/api/remotes': [],
		'/api/endpoints': [{ name: 'ep', state: 'up', since_ms: 5, changes: 1, detail: '' }],
		'/api/endpoint/faults': { faults: [] },
	};
	const fetch = async (path) => ({ ok: true, status: 200, text: async () => '', json: async () => answers[path] });
	let columns = null;
	const graph = { create: () => ({ render: (c) => { columns = c; } }) };
	const endpointFaults = { controls: () => document.element('ef') };
	const m = load(['dom', 'api', 'session', 'overview'], { fetch, graph, endpointFaults, setInterval: () => 0 });
	var document = m.document;
	document.element('graph');
	const opened = [];
	m.overview.init({ select: (u) => opened.push(u) });
	m.overview.load();
	await tick();
	await tick();
	const card = columns.flatMap((c) => c.cards).find((c) => c.kind === 'device');
	assert.equal(card.id, 'device:7');
	const [button] = card.head;
	assert.equal(button.tagName, 'button');
	assert.match(button.attributes['aria-label'], /Open pump/);
	button.fire('click');
	card.open();
	assert.deepEqual(opened, [7, 7]);
});

// manage.js with every element it names (the ids that start with m_) registered, over a fake fetch.
function manageOn(replies, open = () => {}) {
	const { fetch, calls } = fakeFetch(replies);
	const m = load(['dom', 'api', 'session', 'manage'], { fetch });
	const source = fs.readFileSync(new URL('../../src/webui/js/manage.js', import.meta.url), 'utf8');
	for (const id of new Set([...source.matchAll(/"(m_[a-z_]+)"/g)].map((x) => x[1]))) {
		m.document.element(id, /_(type|space)$/.test(id) ? 'select' : id.endsWith('funcs') || id.endsWith('list') || id.endsWith('links') ? 'tbody' : 'input');
	}
	let changed = 0;
	m.manage.init({ changed: () => { changed++; }, open });
	m.session.unit = 3;
	const set = (id, v) => { m.document.ids.get(id).value = v; };
	const click = async (id) => { m.document.ids.get(id).fire('click'); await tick(); await tick(); };
	return { ...m, calls, set, click, changes: () => changed, say: (id) => m.document.ids.get(id).textContent };
}

await test('manage: pure bodies of the add forms', () => {
	const { manage } = load(['dom', 'api', 'session', 'manage']);
	assert.deepEqual(plain(manage.deviceBody('7', '')), { body: { unit: 7 } });
	assert.deepEqual(plain(manage.deviceBody('7', 'pump')), { body: { unit: 7, name: 'pump' } });
	assert.match(manage.deviceBody('256', '').error, /0 to 255/);
	assert.match(manage.deviceBody('x', '').error, /whole number/);
	const f = { name: 'level', type: 'float32', space: 'input', address: '4', value: '1.5', unit: 'm', min: '0', max: '10' };
	assert.deepEqual(plain(manage.pointBody(f)), { body: { name: 'level', type: 'float32', space: 'input', address: 4, value: 1.5, unit: 'm', min: 0, max: 10 } });
	assert.deepEqual(plain(manage.pointBody({ name: 'x', type: 'u16', space: '', address: '', value: '', unit: '', min: '', max: '' })), { body: { name: 'x', type: 'u16' } });
	assert.match(manage.pointBody({ ...f, address: '70000' }).error, /0 to 65535/);
	assert.match(manage.pointBody({ ...f, max: '' }).error, /together/);
	assert.match(manage.pointBody({ ...f, space: '' }).error, /needs a table/);
	assert.match(manage.pointBody({ ...f, name: '' }).error, /name/);
	assert.deepEqual(plain(manage.valuesOf('1, 2 3')), [1, 2, 3]);
	assert.equal(manage.valuesOf('1, x'), null);
});

await test('manage: Add device lists it with Open and Remove; Remove sends DELETE and drops it', async () => {
	let opened = null;
	const t = manageOn([{ status: 201, json: {} }, { status: 200, json: {} }, { status: 200, json: {} }], (u) => { opened = u; });
	t.set('m_dev_unit', '9');
	await t.click('m_dev_add');
	assert.equal(t.calls[0].init.method, 'POST');
	assert.equal(t.calls[0].path, '/api/devices');
	assert.equal(t.calls[0].init.body, '{"unit":9}');
	assert.match(t.say('m_err'), /Added unit 9; attach it/);
	assert.equal(t.manage.has(9), true);
	const [open, remove] = t.document.ids.get('m_list').children[0].children[2].children.filter((c) => c.tagName === 'button');
	open.fire('click');
	assert.equal(opened, 9);
	remove.fire('click');
	await tick();
	await tick();
	assert.equal(t.calls[1].init.method, 'DELETE');
	assert.equal(t.calls[1].path, '/api/devices/9');
	assert.equal(t.manage.has(9), false);
	t.set('m_dev_rmunit', '4');
	await t.click('m_dev_rm');
	assert.equal(t.calls[2].path, '/api/devices/4');
});

await test('manage: a refusal of the server is shown and nothing else happens', async () => {
	const t = manageOn([{ status: 422, json: { error: 'unit 9 is in use' } }]);
	t.set('m_dev_unit', '9');
	await t.click('m_dev_add');
	assert.equal(t.say('m_err'), 'unit 9 is in use');
	assert.equal(t.changes(), 0);
	t.set('m_dev_unit', 'abc');
	await t.click('m_dev_add');
	assert.equal(t.calls.length, 1, 'a bad unit is not sent');
	assert.match(t.say('m_err'), /0 to 255/);
});

await test('manage: point, function and endpoint forms send what the API documents, on the device on screen', async () => {
	const ok = { status: 201, json: {} };
	const t = manageOn([ok, ok, ok, { status: 200, json: { functions: [] } }, { status: 200, json: [] }, ok, ok]);
	t.set('m_pt_name', 'level'); t.set('m_pt_type', 'u16'); t.set('m_pt_space', 'holding'); t.set('m_pt_addr', '12');
	await t.click('m_pt_add');
	assert.equal(t.calls[0].path, '/api/devices/3/points');
	assert.equal(t.calls[0].init.body, '{"name":"level","type":"u16","space":"holding","address":12}');
	t.set('m_pt_rmname', 'old point');
	await t.click('m_pt_rm');
	assert.equal(t.calls[1].init.method, 'DELETE');
	assert.equal(t.calls[1].path, '/api/devices/3/points/old%20point');
	t.set('m_fn_name', 'hello'); t.set('m_fn_code', '65'); t.set('m_fn_cases', '(on (modbus "01") (reply "AA"))');
	await t.click('m_fn_add');
	assert.equal(t.calls[2].path, '/api/devices/3/functions');
	assert.deepEqual(JSON.parse(t.calls[2].init.body), { name: 'hello', code: 65, cases: '(on (modbus "01") (reply "AA"))' });
	t.set('m_att_name', 'tcp-1');
	await t.click('m_att_attach');
	assert.equal(t.calls.at(-1).init.method, 'PUT');
	assert.equal(t.calls.at(-1).path, '/api/devices/3/endpoints/tcp-1');
	await t.click('m_att_detach');
	assert.equal(t.calls.at(-1).init.method, 'DELETE');
});

await test('manage.loadDevice: lists the functions with Remove, and a callback function says so', async () => {
	const t = manageOn([{ status: 200, json: { functions: [{ name: 'hello', code: 65, cases: 1, callback: false }, { name: 'cb', code: 66, cases: 0, callback: true }] } }, { status: 200, json: [{ name: 'ep' }] }, { status: 200, json: {} }]);
	await t.manage.loadDevice();
	const rows = t.document.ids.get('m_funcs').children;
	assert.equal(rows.length, 2);
	assert.equal(rows[0].children[2].textContent, '1 case');
	assert.equal(rows[1].children[2].textContent, 'host callback');
	assert.equal(t.document.ids.get('m_eps').children[0].value, 'ep');
	rows[0].children[3].children[0].fire('click');
	await tick();
	assert.equal(t.calls[2].path, '/api/devices/3/functions/hello');
});

await test('manage: pure bodies of the endpoint and remote forms and the paths of the Modbus objects', () => {
	const { manage } = load(['dom', 'api', 'session', 'manage']);
	const f = { name: 'ep2', link: 'udp', framing: 'rtu', address: '', port: '1503', unit: '' };
	assert.deepEqual(plain(manage.linkBody(f, false)), { body: { name: 'ep2', link: 'udp', framing: 'rtu', port: 1503 } });
	assert.deepEqual(plain(manage.linkBody({ ...f, address: '10.0.0.2', port: '', unit: '3' }, true)), { body: { name: 'ep2', link: 'udp', framing: 'rtu', address: '10.0.0.2', unit: 3 } });
	assert.match(manage.linkBody({ ...f, name: '' }, false).error, /name/);
	assert.match(manage.linkBody({ ...f, port: '70000' }, false).error, /0 to 65535/);
	assert.match(manage.linkBody({ ...f, unit: '' }, true).error, /Unit/);
	assert.deepEqual(plain(manage.linkBody({ ...f, link: 'tcp', framing: 'mqtt', port: '' }, false)), { body: { name: 'ep2', link: 'tcp', framing: 'mqtt' } });
	assert.deepEqual(plain(manage.linkBody({ ...f, link: 'tcp', framing: 'mqtt', port: '1883' }, false)), { body: { name: 'ep2', link: 'tcp', framing: 'mqtt', port: 1883 } });
	assert.match(manage.linkBody({ ...f, link: 'udp', framing: 'mqtt' }, false).error, /tcp/);
	assert.match(manage.linkBody({ ...f, link: 'tcp', framing: 'mqtt', unit: '3' }, true).error, /Modbus client/);
	assert.equal(manage.objectPath('fifo', { address: '5' }), '/modbus/fifo/5');
	assert.equal(manage.objectPath('file', { file: '4', record: '0' }), '/modbus/files/4/0');
	assert.equal(manage.objectPath('canopen', { node: '1', index: '24576', subindex: '0' }), '/modbus/canopen/1/24576/0');
	assert.equal(manage.objectPath('canopen', { node: '1', index: '', subindex: '0' }), null);
});

await test('manage: Add and Remove of endpoints and remotes, with the lists read again', async () => {
	const ok = { status: 201, json: {} };
	const t = manageOn([ok, { status: 200, json: [{ name: 'ep2', state: 'up' }] }, { status: 200, json: [{ name: 'plc', address: '10.0.0.2:502' }] }, { status: 200, json: {} }, { status: 200, json: [] }, { status: 200, json: [] }, ok, { status: 200, json: [] }, { status: 200, json: [] }]);
	t.set('m_ep_name', 'ep2'); t.set('m_ep_link', 'tcp'); t.set('m_ep_framing', 'mbap'); t.set('m_ep_port', '1503');
	await t.click('m_ep_add');
	assert.equal(t.calls[0].path, '/api/endpoints');
	assert.equal(t.calls[0].init.body, '{"name":"ep2","link":"tcp","framing":"mbap","port":1503}');
	const rows = t.document.ids.get('m_links').children;
	assert.equal(rows.length, 2, 'an endpoint and a remote');
	assert.match(rows[0].children[1].textContent, /ep2 \(up\)/);
	rows[0].children[2].children[0].fire('click');
	await tick();
	assert.equal(t.calls[3].init.method, 'DELETE');
	assert.equal(t.calls[3].path, '/api/endpoints/ep2');
	await tick(); await tick();
	t.set('m_rm_name', 'plc'); t.set('m_rm_unit', '1'); t.set('m_rm_link', 'tcp'); t.set('m_rm_framing', 'mbap'); t.set('m_rm_addr', '10.0.0.2'); t.set('m_rm_port', '502');
	await t.click('m_rm_add');
	assert.equal(t.calls.find((c) => c.path === '/api/remotes' && c.init.method === 'POST').init.body, '{"name":"plc","link":"tcp","framing":"mbap","address":"10.0.0.2","port":502,"unit":1}');
});

await test('manage: the Modbus object forms send PUT with the values and DELETE without', async () => {
	const ok = { status: 201, json: {} };
	const t = manageOn([ok, { status: 200, json: {} }, ok, ok]);
	t.set('m_fifo_address', '5'); t.set('m_fifo_values', '1, 2, 3');
	await t.click('m_fifo_add');
	assert.equal(t.calls[0].init.method, 'PUT');
	assert.equal(t.calls[0].path, '/api/devices/3/modbus/fifo/5');
	assert.equal(t.calls[0].init.body, '{"values":[1,2,3]}');
	await t.click('m_fifo_rm');
	assert.equal(t.calls[1].init.method, 'DELETE');
	assert.equal(t.calls[1].path, '/api/devices/3/modbus/fifo/5');
	t.set('m_file_file', '4'); t.set('m_file_record', '0'); t.set('m_file_values', '9');
	await t.click('m_file_add');
	assert.equal(t.calls[2].path, '/api/devices/3/modbus/files/4/0');
	t.set('m_co_node', '1'); t.set('m_co_index', '8192'); t.set('m_co_values', '1, x');
	await t.click('m_co_add');
	assert.equal(t.calls.length, 3, 'nothing is sent with a missing subindex or a bad value');
	assert.match(t.say('m_derr'), /Fill in node, index, subindex/);
});

await test('plot.tickLabel: full numbers with the decimals the step needs, an exponent only beyond 1e15', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	assert.equal(plot.tickLabel(12345679000, 100), '12345679000');
	assert.equal(plot.tickLabel(12345679100, 100), '12345679100', 'neighbouring ticks stay different');
	assert.equal(plot.tickLabel(0.25, 0.05), '0.25');
	assert.equal(plot.tickLabel(-5, 5), '-5');
	assert.equal(plot.tickLabel(230.5, 0.5), '230.5');
	assert.equal(plot.tickLabel(2e20, 1e19), '2.000e+20');
});

await test('plot.tickMargin: wide enough for the longest label, never narrower than before', () => {
	const { plot } = load(['dom', 'codec', 'session', 'plot']);
	assert.equal(plot.tickMargin(['0', '10', '20']), 56);
	const wide = plot.tickMargin(['12345679000', '12345679100']);
	assert.ok(wide >= 11 * 6.6, 'eleven digits fit');
	assert.ok(wide > plot.tickMargin(['1234']));
	assert.equal(plot.tickMargin([]), 56);
});

if (failed) {
	console.log(`${failed} web UI test${failed === 1 ? '' : 's'} failed`);
	process.exit(1);
}
console.log('web UI module tests passed');
