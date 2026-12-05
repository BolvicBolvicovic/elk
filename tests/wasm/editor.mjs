// Playground editor test: the completion sources of website/playground/js/editor.js offer what fits
// the cursor's context. Run by `make playground` after the bundle and completion data are copied.

import { EditorState, CompletionContext } from '../../website/playground/codemirror.js';
import { ready, sources, LANGS } from '../../website/playground/js/editor.js';

await ready;

function check(ok, what) {
	console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
	if (!ok) process.exit(1);
}

// The labels offered at the `|` of text.
function complete(lang, text) {
	const pos = text.indexOf('|');
	const state = EditorState.create({ doc: text.replace('|', ''), extensions: LANGS[lang]() });
	const result = sources[lang](new CompletionContext(state, pos, true));
	return { labels: (result?.options ?? []).map((o) => o.label), result };
}

let r = complete('scheme', '(se|');
check(r.labels.includes('server') && r.labels.includes('device') && !r.labels.includes('port'), 'Scheme, top level: server and device, no server keys');
r = complete('scheme', '(server (mode tcp) (p|');
check(r.labels.includes('port') && !r.labels.includes('unit-id'), 'Scheme, in (server ...): its keys only');
r = complete('scheme', '(device (unit-id 1) ; (server\n  (holding 0 "(x" (ra|');
check(r.labels.includes('ramp') && r.labels.includes('sine') && !r.labels.includes('unit-id'), 'Scheme, in (holding ...) past a comment and a string: behaviours');
r = complete('scheme', '(device (holding 0 (ramp (f|');
check(r.labels.includes('from') && r.labels.includes('every-ms'), 'Scheme, in (ramp ...): its entries');
check(r.result.from === '(device (holding 0 (ramp ('.length, 'Scheme: the completion replaces the word after the parenthesis');

r = complete('c', 'mogbus_device_set_v|');
check(r.labels.includes('mogbus_device_set_value') && r.labels.includes('MOGBUS_HOLDING'), 'C: functions and constants');
const set = r.result.options.find((o) => o.label === 'mogbus_device_set_value');
check(typeof set.apply === 'function' && /double value/.test(set.detail), 'C: a function inserts its parameters and shows its prototype');
r = complete('c', 'options.po|');
check(r.labels.includes('port') && !r.labels.includes('mogbus_create'), 'C: struct fields after a dot');

r = complete('python', 'import mogbus\nctx = mogbus.Context()\ndev = ctx.add_device(1)\ndev.add_p|');
check(r.labels.includes('add_point') && r.result.options.every((o) => o.detail.startsWith('Device.')), 'Python: dev = ctx.add_device() gives Device members');
r = complete('python', 'import mogbus\nc = mogbus.Client("tcp")\nc.read_h|');
check(r.labels.includes('read_holding_registers') && r.result.options.every((o) => o.detail.startsWith('Client.')), 'Python: c = mogbus.Client() gives Client members');
r = complete('python', 'mogbus.Cl|');
check(r.labels.includes('Client') && r.labels.includes('Context'), 'Python: package names after mogbus.');

console.log('playground editor test passed');
