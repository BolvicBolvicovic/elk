// The device panel of the playground: the points table, plot and write form of the web UI
// (src/webui/js/table.js, plot.js, plot_add.js, poll.js, writer.js, slider.js, manage.js, faults.js and actions.js, loaded by
// index.html as globals),
// over the page's `api` (api_worker.js). It is the playground's counterpart of the device page of
// src/webui/js/main.js: it wires the hooks of those modules, owns the panel's header, the table and
// view tabs, and starts and stops what a device on screen needs (the poller, the plot).
//
// A device card opens the panel (openDevice), which takes the place of the graph; the cross closes it.
// updateDevices() runs with every snapshot of the runtime and closes the panel when its device is gone
// (a new run). Pausing the page pauses the poller (setPaused): session.paused is what poll.js reads.

const $ = (id) => document.getElementById(id);

let unit = null;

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

// Wires the modules once, at start-up, as src/webui/js/main.js does.
export function initDeviceView() {
	table.init({
		plotted: (space, address) => plot.find(space, address) !== null,
		togglePlot: plot.toggle,
		pick: writer.pick,
		refresh: poll.refresh,
		loading: slider.reset,
		listed: (pts) => manage.names(pts.map((p) => p.name)),
	});
	plot.init({
		refresh: poll.refresh,
		changed: () => { table.syncChecks(); plotAdd.fill(); },
	});
	plotAdd.init();
	slider.init({ pinned: table.setPinned, point: table.point, value: table.value });
	writer.init({ refresh: poll.refresh, pinned: table.setPinned, follow: slider.follow });
	faults.init();
	manage.init({ changed: () => { if (unit === null) { manage.loadOverview(); manage.loadLinks(); } else table.load(); } });
	$('manage_page').ontoggle = () => { if ($('manage_page').open) { manage.loadOverview(); manage.loadLinks(); } };
	poll.init();
	$('refresh').onclick = poll.refresh;
	tabs($('tabs'), codec.SPACES, session.space, (space) => {
		session.space = space;
		plotAdd.showSpace(space);
		table.load();
	});
	tabs($('views'), ['Table', 'Plot'], 'Table', (name) => {
		session.view = name.toLowerCase();
		$('tableview').hidden = session.view !== 'table';
		$('plotview').hidden = session.view !== 'plot';
		plot.draw();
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
	$('manage_page').hidden = true;
	$('device_page').hidden = false;
	plot.reset();
	plotAdd.reset();
	table.load();
	faults.load();
	manage.loadDevice();
	actions.load();
	plotAdd.fill();
	poll.start();
	plot.draw();
	$('device_close').focus();
}

export function closeDevice() {
	if (unit === null) return;
	unit = null;
	session.unit = null;
	session.page = 'overview';
	session.gen++;
	poll.clearRate();
	$('device_page').hidden = true;
	$('graph').hidden = false;
	$('manage_page').hidden = false;
}

// What the runtime reports now (the devices of a snapshot): the panel closes when its device is gone.
export function updateDevices(devices) {
	if (unit !== null && !devices.some((d) => d.unit === unit)) closeDevice();
}

// The page's Pause and Resume: the poller stops reading and the plot stops its clock.
export function setPaused(paused) {
	session.paused = paused;
	poll.clearRate();
	plot.freeze();
}
