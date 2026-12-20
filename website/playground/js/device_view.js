// The device panel of the playground: the points table and the write form of the web UI
// (src/webui/js/table.js and writer.js, loaded by index.html as globals), over the page's `api`
// (api_worker.js). It is the playground's counterpart of the device page of src/webui/js/main.js:
// it wires the hooks of the two modules, owns the panel's header and the table tabs, and reads the
// values of the rows on screen.
//
// A device card opens the panel (openDevice), which takes the place of the graph; the cross
// closes it. updateDevices() runs with every snapshot of the runtime: it reads the values again,
// and closes the panel when its device is gone (a new run).

const $ = (id) => document.getElementById(id);

let unit = null;
let busy = false;

// One segmented tab per name in host; pick(name) runs on a click (the same markup as the web UI's).
function tabs(host, names, current, pick) {
	for (const name of names) {
		const b = document.createElement('button');
		b.type = 'button';
		b.textContent = name;
		b.setAttribute('role', 'tab');
		b.setAttribute('aria-selected', String(name === current));
		b.onclick = () => {
			for (const c of host.children) c.setAttribute('aria-selected', String(c === b));
			pick(name);
		};
		host.append(b);
	}
}

// Reads the values of the rows on screen into the table: contiguous points of the table become one
// raw read (125 registers, 2000 bits at most), as src/webui/js/poll.js does.
function refresh() {
	if (busy || unit === null) return;
	const gen = session.gen;
	const limit = codec.isBit(session.space) ? 2000 : 125;
	const runs = [];
	let cur = null;
	for (const row of [...table.rows()].sort((a, b) => a.pt.address - b.pt.address)) {
		const end = row.pt.address + row.pt.registers;
		if (cur && cur.end === row.pt.address && end - cur.start <= limit) {
			cur.rows.push(row);
			cur.end = end;
		} else {
			runs.push(cur = { start: row.pt.address, end, rows: [row] });
		}
	}
	busy = true;
	Promise.all(runs.map((run) => api.call('GET', `${session.base()}/${session.space}/${run.start}?count=${run.end - run.start}`).then((j) => {
		if (gen !== session.gen) return;
		for (const row of run.rows) {
			const at = row.pt.address - run.start;
			const regs = j.values.slice(at, at + row.pt.registers);
			table.showValue(row, codec.decode(row.pt, regs), regs);
		}
	}, (e) => {
		if (gen === session.gen) run.rows.forEach((row) => table.showError(row, e.message));
	}))).finally(() => { busy = false; });
}

// Wires the modules once, at start-up.
export function initDeviceView() {
	table.init({ plotted: () => false, togglePlot() {}, pick: writer.pick, refresh });
	writer.init({ refresh });
	tabs($('tabs'), codec.SPACES, session.space, (space) => {
		session.space = space;
		table.load();
	});
	$('device_close').onclick = closeDevice;
	$('device_page').onkeydown = (e) => {
		if (e.key === 'Escape' && !e.defaultPrevented) closeDevice();
	};
}

// Shows the device with this unit id in place of the graph.
export function openDevice(u, name) {
	if (unit === u && !$('device_page').hidden) return;
	unit = u;
	session.unit = u;
	session.page = 'device';
	$('device_title').textContent = `${name || 'device'} · unit ${u}`;
	dom.say('message', '', false);
	$('graph').hidden = true;
	$('device_page').hidden = false;
	table.load();
	$('device_close').focus();
}

export function closeDevice() {
	if (unit === null) return;
	unit = null;
	session.unit = null;
	session.page = 'overview';
	session.gen++;
	$('device_page').hidden = true;
	$('graph').hidden = false;
}

// What the runtime reports now (the devices of a snapshot): the panel closes when its device is gone,
// else the values are read again unless the page is paused.
export function updateDevices(devices, paused) {
	if (unit === null) return;
	if (!devices.some((d) => d.unit === unit)) closeDevice();
	else if (!paused) refresh();
}
