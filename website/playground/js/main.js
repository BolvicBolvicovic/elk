// The playground page: node list and editor, the graph of what runs, the one-off client and its
// console. All elk work happens in the runtime worker; this file only renders and sends commands.
// The graph is the web UI's (src/webui/js/graph.js, loaded by index.html as the global `graph`).

import { examples, templates } from './examples.js';
import { createEditor } from './editor.js';
import { SHORTCUTS, matches } from './shortcuts.js';
import { rename, move, full, pack, unpack, encode, decode, exportNode, exportAll, importFile, LIMITS } from './nodes.js';

const $ = (id) => document.getElementById(id);
const el = (tag, cls, text) => {
	const e = document.createElement(tag);
	if (cls) e.className = cls;
	if (text !== undefined) e.textContent = text;
	return e;
};

const LANGS = { scheme: 'Scheme', c: 'C', python: 'Python' };
const LOG_LINES = 100;	// kept per node

let worker = null;
let layout = null;
let nodes = [];
let selected = 0;
let nextId = 1;
let lastState = null;
let running = false;
let paused = false;
let nodeLogs = new Map();	// node id -> [{ level, text }], shown in the node's card
const pending = new Map();
const view = graph.create($('graph'), 'Nothing runs yet. Pick an example and press Run.');

// ---- runtime -------------------------------------------------------------------------------

function startWorker() {
	worker?.terminate();
	worker = new Worker(new URL('./runtime.js', import.meta.url), { type: 'module' });
	worker.onmessage = ({ data }) => handlers[data.type](data);
	api.attach(worker);
	worker.onerror = (e) => { status(`runtime failed: ${e.message}`); };
	$('run').disabled = true;
	status('loading…');
}

const handlers = {
	'http-reply': (data) => api.reply(data),
	ready: ({ layout: l }) => {
		layout = l;
		$('run').disabled = false;
		status('ready');
	},
	// A log line of a node goes to its card, one of a one-off request to the console, the
	// runtime's own (node null) to the status.
	log: ({ level, text, node }) => {
		if (node === 'request') return log(level, text);
		if (node === null || node === undefined) return status(text);
		const lines = nodeLogs.get(node) ?? [];
		lines.push({ level, text });
		if (lines.length > LOG_LINES) lines.splice(0, lines.length - LOG_LINES);
		nodeLogs.set(node, lines);
	},
	error: ({ node, text, line }) => {
		const i = nodes.findIndex((n) => n.id === node);
		if (i >= 0) select(i);
		showError(line ? `line ${line}: ${text}` : text, line);
		setRunning(false);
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
	nodeLogs = new Map();
	render({ servers: [], devices: [], remotes: [], clients: [] });
	status('starting…');
	setRunning(true);
	// A fresh worker per run: whatever the previous code did (even an endless loop) is gone.
	startWorker();
	const go = handlers.ready;
	handlers.ready = (msg) => {
		go(msg);
		handlers.ready = go;
		worker.postMessage({ type: 'run', nodes: nodes.map(({ id, lang, source }) => ({ id, lang, source })) });
	};
}

// Run before the first run and after an error; Pause/Resume with Restart next to it while running.
function setRunning(on) {
	running = on;
	paused = false;
	$('run').textContent = on ? 'Pause' : 'Run';
	$('run').title = on ? 'Stop stepping the servers and the loops; Resume goes on from here' : 'Run every node (Ctrl+Enter)';
	$('run').setAttribute('aria-pressed', 'false');
	$('restart').hidden = !on;
}

function pause() {
	paused = !paused;
	worker.postMessage({ type: paused ? 'pause' : 'resume' });
	$('run').textContent = paused ? 'Resume' : 'Pause';
	$('run').setAttribute('aria-pressed', String(paused));
	status(paused ? 'paused' : 'running');
}

// ---- nodes and editor ----------------------------------------------------------------------

function load(example) {
	nodes = example.nodes.map((n) => ({ ...n, id: nextId++ }));
	select(0);
}

// The nodes are kept in the browser's storage after every change, and restored on the next visit.
// A shared link in the address bar is stale after the first edit, so it goes.
const STORE = 'elk-playground';
let saveTimer = 0;
function save() {
	clearTimeout(saveTimer);
	saveTimer = setTimeout(() => {
		if (location.hash.startsWith('#p=')) history.replaceState(null, '', location.pathname + location.search);
		try { localStorage.setItem(STORE, pack(nodes)); } catch { /* storage is full or off: nothing is kept */ }
	}, 400);
}

const editor = createEditor($('editor'), {
	onChange: (text) => { if (nodes[selected]) { nodes[selected].source = text; save(); } },
	onRun: () => { if (!$('run').disabled) run(); },
});

function select(i) {
	selected = i;
	editor.show(nodes[i]);
	renderNodes();
}

function renderNodes() {
	save();
	const list = $('nodes');
	list.replaceChildren();
	nodes.forEach((n, i) => {
		const li = el('li', i === selected ? 'on' : '');
		const tab = el('button', 'pg-node', `${n.name}`);
		tab.setAttribute('role', 'tab');
		tab.setAttribute('aria-selected', String(i === selected));
		tab.append(el('small', '', ` ${LANGS[n.lang] ?? n.lang}`));
		tab.title = 'Double-click or press F2 to rename';
		tab.onclick = () => { if (i !== selected) select(i); };
		tab.ondblclick = () => renameNode(i, tab);
		tab.onkeydown = (e) => {
			if (matches(e, 'rename')) { e.preventDefault(); renameNode(i, tab); }
			else if (matches(e, 'move-left') || matches(e, 'move-right')) {
				e.preventDefault();
				moveNode(i, i + (matches(e, 'move-left') ? -1 : 1), true);
			}
		};
		li.draggable = true;
		li.ondragstart = (e) => { e.dataTransfer.setData('text/plain', String(i)); e.dataTransfer.effectAllowed = 'move'; };
		li.ondragover = (e) => { e.preventDefault(); e.dataTransfer.dropEffect = 'move'; };
		li.ondrop = (e) => {
			e.preventDefault();
			moveNode(Number(e.dataTransfer.getData('text/plain')), i, false);
		};
		const copy = el('button', 'pg-copy', '⧉');
		copy.title = `Copy the code of ${n.name} to the clipboard`;
		copy.setAttribute('aria-label', copy.title);
		copy.onclick = async () => {
			try {
				await navigator.clipboard.writeText(n.source);
				status(`copied the code of ${n.name}`);
			} catch {
				status('the browser refused to copy; select the code and copy it by hand');
			}
		};
		const del = el('button', 'pg-del', '×');
		del.title = `Remove ${n.name}`;
		del.onclick = () => {
			editor.forget(n);
			nodes.splice(i, 1);
			select(Math.max(0, Math.min(selected, nodes.length - 1)));
		};
		li.append(tab, copy, del);
		list.append(li);
	});
}

const noRoom = () => status(`At most ${LIMITS.nodes} nodes`);

// Moves node `from` to `to`: the order of the tabs is the order the nodes are built in, so the next
// run uses it. The selection stays on the same node; `focus` keeps the keyboard on its tab.
function moveNode(from, to, focus) {
	const id = nodes[selected]?.id;
	if (!move(nodes, from, to)) return;
	select(Math.max(0, nodes.findIndex((n) => n.id === id)));
	if (focus) $('nodes').querySelectorAll('.pg-node')[to].focus();
	status('moved; the next run builds the nodes in this order');
}

// Swaps the tab of node i for an input: Enter keeps the new name, Escape or leaving the input keeps
// the old one. A refused name stays in the input, with the reason in the status.
function renameNode(i, tab) {
	const n = nodes[i];
	const input = el('input', 'pg-rename');
	input.value = n.name;
	input.setAttribute('aria-label', `New name of ${n.name}`);
	let done = false;
	const finish = (keep) => {
		if (done) return;
		if (keep) {
			const { name, why } = rename(nodes, n.id, input.value);
			if (name === null) return status(why);
		}
		done = true;
		editor.rename(n);
		renderNodes();
		if (keep) status('renamed');
	};
	input.onkeydown = (e) => {
		if (e.key === 'Enter') finish(true);
		else if (e.key === 'Escape') finish(false);
		e.stopPropagation();
	};
	input.onblur = () => finish(false);
	tab.replaceChildren(input);
	input.focus();
	input.select();
}

function showError(text, line) {
	$('error').hidden = !text;
	$('error').textContent = text;
	editor.mark(line, text);
}

// ---- graph ---------------------------------------------------------------------------------

// A button that shows the code of node id (its tab), or nothing when the node is gone.
function codeLink(id, what) {
	const i = nodes.findIndex((n) => n.id === id);
	if (i < 0) return [];
	const b = el('button', 'pg-code-link', nodes[i].name);
	b.title = `Show the code of ${nodes[i].name}, which ${what}`;
	b.onclick = () => select(i);
	return [b];
}

// Clients (one card per node that opened one), servers, devices, remotes. A node's log goes to its
// client card, else to the first device it added; a node with neither shows no log.
function render(state) {
	const serverId = (s) => `server:${s.id || `${s.transport}:${s.port}`}`;
	const clientNodes = [...new Set(state.clients.map((c) => c.node))];
	const logShown = new Set(clientNodes);
	const clients = clientNodes.map((node) => {
		const mine = state.clients.filter((c) => c.node === node);
		return {
			id: `client:${node}`, kind: 'client', title: `${mine[0].transport} client`, head: codeLink(node, 'runs this client'),
			links: state.servers.filter((s) => mine.some((c) => c.transport === s.transport && c.port === s.port)).map(serverId),
			lines: mine.map((c) => ({ text: `${c.transport} ${c.host}:${c.port}`, cls: 'mono' })),
			log: nodeLogs.get(node),
		};
	});
	const servers = state.servers.map((s) => ({
		id: serverId(s), kind: 'server', title: s.id || 'server', count: s.requests,
		links: state.devices.filter((d) => (d.servers.length ? d.servers.includes(s.id) : !s.id)).map((d) => `device:${d.unit}`),
		lines: [{ text: `${s.transport} ${s.address}:${s.port}`, cls: 'mono' },
			{ text: `${s.connections} connection${s.connections === 1 ? '' : 's'} · ${s.requests} requests`, cls: 'faint' }],
		body: [endpointFaultControls(s)],
	}));
	const devices = state.devices.map((d) => {
		const owner = state.owners?.[d.unit];
		const log = owner !== undefined && !logShown.has(owner) ? nodeLogs.get(owner) : undefined;
		if (owner !== undefined) logShown.add(owner);
		return {
			id: `device:${d.unit}`, kind: 'device', title: d.name || 'device', head: codeLink(owner, 'adds this device'),
			lines: [{ text: `unit ${d.unit}`, cls: 'faint' }], body: [pointTable(d), faultControls(d)], log,
		};
	});
	const remotes = state.remotes.map((r) => ({
		id: `remote:${r.name}`, kind: 'remote', title: r.name, bad: !r.ok,
		lines: [{ text: r.address, cls: 'mono' }, { text: r.error || (r.ok ? 'replying' : 'no reply yet'), cls: 'faint' }],
	}));
	view.render([
		{ title: 'Clients', cards: clients },
		{ title: 'Servers', cards: servers },
		{ title: 'Devices', cards: devices },
		{ title: 'Remotes', cards: remotes },
	]);
	renderClientServers(state.servers);
}

function pointTable(d) {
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
	return table;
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
const FAULT_FIELDS = { delay: ['percent', 'delay_ms'], error: ['percent', 'code'] };

function faultControls(d) {
	const box = el('div', 'pg-faults');
	for (const f of d.faults) {
		const chip = el('button', 'pg-chip', `${f.name} ${f.scheduled ? 'scheduled' : `${f.percent}%`}${f.name === 'delay' ? ` ${f.delay_ms} ms` : ''} ×`);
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
	const used = () => FAULT_FIELDS[layout.faults[kind.value]] ?? ['percent'];
	const show = () => {
		for (const [name, label] of Object.entries(fields)) label.hidden = !used().includes(name);
	};
	kind.onchange = show;
	show();
	const set = el('button', '', 'Set');
	form.append(kind, ...Object.values(fields), set);
	form.onsubmit = (e) => {
		e.preventDefault();
		// Only the shown fields: the library rejects a field the kind does not use.
		const params = {};
		for (const name of used()) params[name] = Number(fields[name].querySelector('input, select').value);
		worker.postMessage({ type: 'fault', unit: d.unit, kind: Number(kind.value), params });
		add.open = false;
	};
	add.append(form);
	box.append(add);
	return box;
}

// The controls are the web UI's shared module (src/webui/js/endpoint_faults.js): it knows the five
// endpoint kinds and their fields, this page maps the kind name to the runtime's fault index.
function endpointFaultControls(s) {
	const kind = (name) => layout.faults.indexOf(name === 'corrupt' ? 'corrupt-pdu' : name);
	return endpointFaults.controls(s.faults,
		(name, params) => worker.postMessage({ type: 'endpoint-fault', index: s.index, kind: kind(name), params }),
		(name) => worker.postMessage({ type: 'endpoint-fault', index: s.index, kind: kind(name) }));
}

// ---- one-off client and console ------------------------------------------------------------

function renderClientServers(servers) {
	const sel = $('c-server');
	const keep = sel.value;
	const options = servers.filter((s) => ['tcp', 'udp', 'rtu-tcp', 'rtu-udp', 'ascii-tcp', 'ascii-udp'].includes(s.transport))
		.map((s) => new Option(`${s.id ? `${s.id} · ` : ''}${s.transport} :${s.port}`, `${s.transport} ${s.port}`));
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
	if (!worker || !running || !$('c-server').value) return log('warn', 'nothing to talk to: run a server first');
	const [transport, port] = $('c-server').value.split(' ');
	const req = { type: 'request', id: ++requestId, transport, host: '127.0.0.1', port: Number(port),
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
	if (full(nodes)) { $('add').value = ''; return noRoom(); }
	nodes.push({ id: nextId++, lang: t.lang ?? $('add').value, name: `${t.name} ${nodes.length + 1}`, source: t.source });
	$('add').value = '';
	select(nodes.length - 1);
};
$('run').onclick = () => (running ? pause() : run());
$('restart').onclick = run;
$('client').onsubmit = sendRequest;
$('c-fc').onchange = updateClientFields;
document.addEventListener('keydown', (e) => {
	if (e.defaultPrevented) return;	// handled by the editor
	if (matches(e, 'run')) { e.preventDefault(); if (!$('run').disabled) run(); }
	else if (matches(e, 'help') && !e.target.closest('.cm-editor, input, select, textarea')) { e.preventDefault(); $('shortcuts').showModal(); }
});

// The shortcuts dialog (a modal <dialog>: Esc closes it and focus stays inside), from the table.
const listing = $('shortcuts-list');
for (const { keys, does } of SHORTCUTS) {
	const row = el('tr');
	row.append(el('th', '', keys), el('td', '', does));
	listing.append(row);
}
$('shortcuts-open').onclick = () => $('shortcuts').showModal();
$('shortcuts-close').onclick = () => $('shortcuts').close();

// A link of the address bar wins over the storage; either one is read as untrusted text, and on
// anything unreadable the first example is shown.
async function restore() {
	let found = null;
	const link = location.hash.match(/^#p=([A-Za-z0-9_-]+)$/);
	if (link) {
		found = await decode(link[1]);
		history.replaceState(null, '', location.pathname + location.search);
		if (!found) showError('The shared link could not be read; showing the first example instead.');
	} else {
		try { found = unpack(localStorage.getItem(STORE)); } catch { /* storage is off */ }
	}
	if (found) {
		nodes = found.map((n) => ({ ...n, id: nextId++ }));
		select(0);
	} else {
		load(examples[0]);
	}
}

// A file with the nodes, written as a download; nothing leaves the page.
function download({ file, text }) {
	const a = el('a');
	a.href = URL.createObjectURL(new Blob([text], { type: 'text/plain' }));
	a.download = file;
	a.click();
	URL.revokeObjectURL(a.href);
	status(`saved ${file}`);
}
$('export').onclick = () => nodes[selected] && download(exportNode(nodes[selected]));
$('export-all').onclick = () => nodes.length && download(exportAll(nodes));
$('import').onclick = () => $('import-file').click();
$('import-file').onchange = async (e) => {
	const first = nodes.length;
	const refused = [];
	for (const f of e.target.files) {
		const r = importFile(nodes, f.name, await f.text());
		if (r.nodes) nodes.push(...r.nodes.map((n) => ({ ...n, id: nextId++ })));
		else refused.push(r.why);
	}
	e.target.value = '';
	if (nodes.length > first) select(first);
	status(refused.length ? refused.join('; ') : `imported ${nodes.length - first} node(s)`);
};

// The link of the nodes goes in the address bar and the clipboard; it holds the code, so it can be
// long, and some sites cut long links.
$('share').onclick = async () => {
	const url = `${location.origin}${location.pathname}${location.search}#p=${await encode(nodes)}`;
	history.replaceState(null, '', url);
	let copied = true;
	try { await navigator.clipboard.writeText(url); } catch { copied = false; }
	status(`${copied ? 'link copied' : 'link is in the address bar'}${url.length > 8000 ? `; it has ${url.length} characters, so some sites will cut it` : ''}`);
};

await restore();
updateClientFields();
startWorker();
