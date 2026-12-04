// The playground page: node list and editor, the blueprint of what runs, the client and the log.
// All mogbus work happens in the runtime worker; this file only renders and sends commands.

import { examples, templates } from './examples.js';
import { createEditor } from './editor.js';

const $ = (id) => document.getElementById(id);
const el = (tag, cls, text) => {
	const e = document.createElement(tag);
	if (cls) e.className = cls;
	if (text !== undefined) e.textContent = text;
	return e;
};

const LANGS = { scheme: 'Scheme', c: 'C', python: 'Python' };

let worker = null;
let layout = null;
let nodes = [];
let selected = 0;
let nextId = 1;
let lastState = null;
let lastRequests = new Map();
const pending = new Map();

// ---- runtime -------------------------------------------------------------------------------

function startWorker() {
	worker?.terminate();
	worker = new Worker(new URL('./runtime.js', import.meta.url), { type: 'module' });
	worker.onmessage = ({ data }) => handlers[data.type](data);
	worker.onerror = (e) => { status(`runtime failed: ${e.message}`); };
	$('run').disabled = true;
	status('loading…');
}

const handlers = {
	ready: ({ layout: l }) => {
		layout = l;
		$('run').disabled = false;
		status('ready');
	},
	log: ({ level, text }) => log(level, text),
	error: ({ node, text, line }) => {
		const i = nodes.findIndex((n) => n.id === node);
		if (i >= 0) select(i);
		showError(line ? `line ${line}: ${text}` : text, line);
		status('error');
	},
	state: ({ state }) => {
		if (!lastState) status('running');
		lastState = state;
		render(state);
	},
	reply: ({ id, values, error }) => {
		pending.get(id)?.(values, error);
		pending.delete(id);
	},
};

function run() {
	showError('');
	lastState = null;
	lastRequests = new Map();
	render({ servers: [], devices: [], remotes: [] });
	status('starting…');
	// A fresh worker per run: whatever the previous code did (even an endless loop) is gone.
	startWorker();
	const go = handlers.ready;
	handlers.ready = (msg) => {
		go(msg);
		handlers.ready = go;
		worker.postMessage({ type: 'run', nodes: nodes.map(({ id, lang, source }) => ({ id, lang, source })) });
	};
}

// ---- nodes and editor ----------------------------------------------------------------------

function load(example) {
	nodes = example.nodes.map((n) => ({ ...n, id: nextId++ }));
	select(0);
}

const editor = createEditor($('editor'), {
	onChange: (text) => { if (nodes[selected]) nodes[selected].source = text; },
	onRun: () => { if (!$('run').disabled) run(); },
});

function select(i) {
	selected = i;
	editor.show(nodes[i]);
	renderNodes();
}

function renderNodes() {
	const list = $('nodes');
	list.replaceChildren();
	nodes.forEach((n, i) => {
		const li = el('li', i === selected ? 'on' : '');
		const tab = el('button', 'pg-node', `${n.name}`);
		tab.setAttribute('role', 'tab');
		tab.setAttribute('aria-selected', String(i === selected));
		tab.append(el('small', '', ` ${LANGS[n.lang] ?? n.lang}`));
		tab.onclick = () => select(i);
		const del = el('button', 'pg-del', '×');
		del.title = `Remove ${n.name}`;
		del.onclick = () => {
			editor.forget(n);
			nodes.splice(i, 1);
			select(Math.max(0, Math.min(selected, nodes.length - 1)));
		};
		li.append(tab, del);
		list.append(li);
	});
}

function showError(text, line) {
	$('error').hidden = !text;
	$('error').textContent = text;
	editor.mark(line, text);
}

// ---- blueprint -----------------------------------------------------------------------------

function render(state) {
	const empty = !state.servers.length && !state.devices.length;
	$('empty').hidden = !empty;
	$('servers').replaceChildren(...state.servers.map(serverCard));
	$('devices').replaceChildren(...state.devices.map(deviceCard));
	$('remotes').replaceChildren(...state.remotes.map(remoteCard));
	$('remotes-col').hidden = !state.remotes.length;
	renderClientServers(state.servers);
	requestAnimationFrame(() => drawEdges(state));
}

function serverCard(s) {
	const key = s.id || `${s.mode}:${s.port}`;
	const busy = (s.requests - (lastRequests.get(key) ?? s.requests)) > 0;
	lastRequests.set(key, s.requests);
	const card = el('article', `pg-card pg-server${busy ? ' busy' : ''}`);
	card.dataset.server = s.id;
	card.append(el('h4', '', s.id || 'server'),
		    el('p', 'pg-mono', `${s.mode} ${s.bind}:${s.port}`),
		    el('p', 'pg-faint', `${s.connections} connection${s.connections === 1 ? '' : 's'} · ${s.requests} requests`));
	return card;
}

function deviceCard(d) {
	const card = el('article', 'pg-card pg-device');
	card.dataset.servers = JSON.stringify(d.servers);
	const head = el('h4', '', `${d.name || 'device'} `);
	const owner = nodes.findIndex((n) => n.id === lastState?.owners?.[d.unit]);
	if (owner >= 0) {
		const code = el('button', 'pg-code-link', nodes[owner].name);
		code.title = `Show the code of ${nodes[owner].name}, which adds this device`;
		code.onclick = () => select(owner);
		head.append(code);
	}
	card.append(head, el('p', 'pg-faint', `unit ${d.unit}`));
	const table = el('table', 'pg-points');
	for (const p of d.points.slice(0, 12)) {
		const tr = el('tr');
		const value = el('td', 'pg-mono', formatValue(p.value));
		if (!p.readOnly && (p.spaceName === 'holding' || p.spaceName === 'coil')) {
			value.classList.add('pg-edit');
			value.title = 'Click to set the value from the host side; the point then belongs to the host and clients can no longer write it';
			value.onclick = () => editValue(value, d.unit, p);
		}
		tr.append(el('td', 'pg-faint', `${p.spaceName} ${p.address}`), value, el('td', 'pg-faint', p.note));
		table.append(tr);
	}
	if (d.points.length > 12) table.append(el('tr', '', `… ${d.points.length - 12} more`));
	card.append(table, faultControls(d));
	return card;
}

function formatValue(v) {
	return Number.isInteger(v) ? String(v) : v.toFixed(2);
}

function editValue(td, unit, p) {
	const input = el('input');
	input.type = 'number';
	input.value = p.value;
	input.className = 'pg-inline';
	td.replaceChildren(input);
	input.focus();
	const done = (commit) => {
		if (commit) worker.postMessage({ type: 'value', unit, space: p.space, address: p.address, value: Number(input.value) });
		td.textContent = formatValue(commit ? Number(input.value) : p.value);
	};
	input.onkeydown = (e) => { if (e.key === 'Enter') done(true); if (e.key === 'Escape') done(false); };
	input.onblur = () => done(false);
}

// The fields a fault kind uses (see docs/user/config/faults/).
const FAULT_FIELDS = { delay: ['percent', 'delay_ms'], exception: ['percent', 'code'] };

function faultControls(d) {
	const box = el('div', 'pg-faults');
	for (const f of d.faults) {
		const chip = el('button', 'pg-chip', `${f.name} ${f.percent}%${f.name === 'delay' ? ` ${f.delay_ms} ms` : ''} ×`);
		chip.title = 'Clear this fault';
		chip.onclick = () => worker.postMessage({ type: 'fault', unit: d.unit, kind: f.kind });
		box.append(chip);
	}
	const add = el('details', 'pg-add-fault');
	add.append(el('summary', '', '+ fault'));
	const form = el('form');
	const kind = el('select');
	layout.faults.forEach((name, i) => kind.append(new Option(name, i)));
	const field = (name, value, min, max) => {
		const label = el('label', '', `${name.replace('_', ' ')} `);
		const input = el('input');
		Object.assign(input, { type: 'number', name, value, min, max });
		label.append(input);
		return label;
	};
	const fields = { percent: field('percent', 100, 1, 100), delay_ms: field('delay_ms', 500, 1, 60000), code: field('code', 4, 1, 11) };
	const show = () => {
		const used = FAULT_FIELDS[layout.faults[kind.value]] ?? ['percent'];
		for (const [name, label] of Object.entries(fields)) label.hidden = !used.includes(name);
	};
	kind.onchange = show;
	show();
	const set = el('button', '', 'Set');
	form.append(kind, ...Object.values(fields), set);
	form.onsubmit = (e) => {
		e.preventDefault();
		const v = (name) => Number(fields[name].querySelector('input').value);
		worker.postMessage({ type: 'fault', unit: d.unit, kind: Number(kind.value),
				     params: { percent: v('percent'), delay_ms: v('delay_ms'), code: v('code') } });
		add.open = false;
	};
	add.append(form);
	box.append(add);
	return box;
}

function remoteCard(r) {
	const card = el('article', `pg-card pg-remote${r.ok ? '' : ' bad'}`);
	card.append(el('h4', '', r.name), el('p', 'pg-mono', r.endpoint), el('p', 'pg-faint', r.error || (r.ok ? 'replying' : 'no reply yet')));
	return card;
}

// Lines from each device to the servers that serve it: a device that names none is on every
// server without an id (see docs/user/library/library-serve.md).
function drawEdges(state) {
	const svg = $('edges');
	const box = $('blueprint').getBoundingClientRect();
	svg.setAttribute('width', $('blueprint').scrollWidth);
	svg.setAttribute('height', $('blueprint').scrollHeight);
	svg.replaceChildren();
	const servers = [...$('servers').children];
	[...$('devices').children].forEach((card) => {
		const ids = JSON.parse(card.dataset.servers);
		for (const s of servers) {
			if (ids.length ? !ids.includes(s.dataset.server) : s.dataset.server) continue;
			const a = s.getBoundingClientRect();
			const b = card.getBoundingClientRect();
			const x1 = a.right - box.left + $('blueprint').scrollLeft, y1 = a.top + a.height / 2 - box.top + $('blueprint').scrollTop;
			const x2 = b.left - box.left + $('blueprint').scrollLeft, y2 = b.top + 24 - box.top + $('blueprint').scrollTop;
			const path = document.createElementNS('http://www.w3.org/2000/svg', 'path');
			path.setAttribute('d', `M${x1},${y1} C${x1 + 40},${y1} ${x2 - 40},${y2} ${x2},${y2}`);
			if (s.classList.contains('busy')) path.classList.add('busy');
			svg.append(path);
		}
	});
}

// ---- client and log ------------------------------------------------------------------------

function renderClientServers(servers) {
	const sel = $('c-server');
	const keep = sel.value;
	const options = servers.filter((s) => ['tcp', 'udp', 'rtu-tcp', 'rtu-udp', 'ascii-tcp', 'ascii-udp'].includes(s.mode))
		.map((s) => new Option(`${s.id ? `${s.id} · ` : ''}${s.mode} :${s.port}`, `${s.mode} ${s.port}`));
	if (options.map((o) => o.value).join() === [...sel.options].map((o) => o.value).join()) return;
	sel.replaceChildren(...options);
	if ([...sel.options].some((o) => o.value === keep)) sel.value = keep;
}

function updateClientFields() {
	const write = Number($('c-fc').value) >= 5;
	$('c-count-l').hidden = write;
	$('c-value-l').hidden = !write;
}

let requestId = 0;
function sendRequest(e) {
	e.preventDefault();
	if (!worker || !$('c-server').value) return log('warn', 'nothing to talk to: run a server first');
	const [mode, port] = $('c-server').value.split(' ');
	const req = { type: 'request', id: ++requestId, mode, host: '127.0.0.1', port: Number(port),
		      unit: Number($('c-unit').value), fc: Number($('c-fc').value), address: Number($('c-address').value),
		      count: Number($('c-count').value), value: Number($('c-value').value) };
	const what = `${$('c-fc').selectedOptions[0].text} ${req.address}${req.fc < 5 ? ` ×${req.count}` : ` = ${req.value}`} @ unit ${req.unit}`;
	pending.set(req.id, (values, error) => {
		if (error) log('error', `${what}: ${error}`);
		else log('ok', req.fc < 5 ? `${what} → [${values.join(', ')}]` : `${what} → ok`);
	});
	worker.postMessage(req);
}

function log(level, text) {
	const li = el('li', `pg-log-${level}`, text);
	$('log').prepend(li);
	while ($('log').children.length > 200) $('log').lastChild.remove();
}

function status(text) {
	$('status').textContent = text;
}

// ---- wiring --------------------------------------------------------------------------------

examples.forEach((ex, i) => $('example').append(new Option(ex.title, i)));
for (const [lang, t] of Object.entries(templates)) $('add').append(new Option(t.label, lang));
$('example').onchange = () => load(examples[$('example').value]);
$('add').onchange = () => {
	const t = templates[$('add').value];
	if (!t) return;
	nodes.push({ id: nextId++, lang: t.lang ?? $('add').value, name: `${t.name} ${nodes.length + 1}`, source: t.source });
	$('add').value = '';
	select(nodes.length - 1);
};
$('run').onclick = run;
$('client').onsubmit = sendRequest;
$('c-fc').onchange = updateClientFields;
document.addEventListener('keydown', (e) => {
	if (e.defaultPrevented) return;	// handled by the editor
	if (e.key === 'Enter' && (e.ctrlKey || e.metaKey)) { e.preventDefault(); if (!$('run').disabled) run(); }
});
window.addEventListener('resize', () => lastState && drawEdges(lastState));
$('blueprint').addEventListener('scroll', () => lastState && drawEdges(lastState));

load(examples[0]);
updateClientFields();
startWorker();
