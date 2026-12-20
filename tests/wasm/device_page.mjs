// The device panel of the playground page (website/playground/index.html) has to offer every element
// the shared modules of the web UI look up by id: table.js, plot.js, plot_add.js, poll.js, writer.js, faults.js and actions.js read them when they are
// initialised and when they render, so a missing one fails at run time, in the browser. Checked here
// from the sources, with no browser. Run by `make playground`.

import fs from 'node:fs';

function check(ok, what) {
	console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
	if (!ok) process.exit(1);
}

const read = (path) => fs.readFileSync(new URL(path, import.meta.url), 'utf8');
const page = read('../../website/playground/index.html');
const present = new Set([...page.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));

// The ids a module names: $("id"), dom.say("id", ...), dom.number("id").
function idsOf(file) {
	// manage.js names its ids as strings of its forms (all start with m_), not only in $() calls.
	if (file === 'manage.js') return [...new Set([...read(`../../src/webui/js/${file}`).matchAll(/"(m_[a-z_]+)"/g)].map((m) => m[1]))];
	return [...new Set([...read(`../../src/webui/js/${file}`).matchAll(/(?:\$|\bdom\.say|\bsay|dom\.number)\("([a-z_]+)"/g)].map((m) => m[1]))];
}

for (const file of ['table.js', 'plot.js', 'plot_add.js', 'poll.js', 'writer.js', 'slider.js', 'manage.js', 'faults.js', 'actions.js']) {
	const ids = idsOf(file);
	check(ids.length > 0, `${file}: found the ids it uses (${ids.join(', ')})`);
	const missing = ids.filter((id) => !present.has(id));
	check(missing.length === 0, `${file}: every id it uses is on the playground page${missing.length ? ` (missing ${missing.join(', ')})` : ''}`);
}

// Every script and stylesheet the page loads from webui/ is one `make playground-webui` copies.
const makefile = read('../../Makefile');
const copied = new Set([...makefile.match(/^PLAYGROUND_WEBUI = [^]*?\n\n/m)[0].matchAll(/[\w/]+\.(?:js|css)/g)].map((m) => m[0].split('/').pop()));
copied.add('device.css');	// copied through its own rule, nested under .pg-device
const loaded = [...page.matchAll(/(?:src|href)="webui\/([^"]+)"/g)].map((m) => m[1]);
check(loaded.length > 0 && loaded.every((f) => copied.has(f)), `the page loads only files make copies to webui/ (${loaded.join(', ')})`);
// No id is on a page twice: a lookup by id finds the first one only.
for (const [name, html] of [['playground page', page], ['web UI page', read('../../src/webui/index.html')]]) {
	const all = [...html.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]);
	const dup = all.filter((id, i) => all.indexOf(id) !== i);
	check(dup.length === 0, `the ${name} has no duplicate id${dup.length ? ` (${[...new Set(dup)].join(', ')})` : ''}`);
}

// A device card of the playground graph opens the panel on a click and has a keyboard button for it.
const main = read('../../website/playground/js/main.js');
check(/open: \(\) => openDevice\(d\.unit/.test(main) && /function pointsButton/.test(main), 'a device card opens the device panel (click, and a points button)');
console.log('device page test passed');
