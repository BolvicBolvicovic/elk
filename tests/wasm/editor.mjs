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

const M = '(device (machine pump (initial idle) (var speed 0) (var armed #f) (state idle) (state run)\n';
r = complete('scheme', `${M} (state s2 (on-tick (set! sp|`);
check(r.labels.includes('speed') && r.labels.includes('armed') && !r.labels.includes('self'), 'Scheme: machine vars in a handler');
check(r.result.options.find((o) => o.label === 'speed').detail === 'var in (machine pump)' && r.result.options[0].type === 'variable', 'Scheme: var detail and type');
r = complete('scheme', `${M} (state s2 (on-tick (when (> (+ speed 1) a|`);
check(r.labels.includes('armed') && r.result.from === `${M} (state s2 (on-tick (when (> (+ speed 1) `.length, 'Scheme: nested expression, from at the symbol start');
r = complete('scheme', `${M} (transition idle |`);
check(r.labels.join() === 'idle,run', 'Scheme: state names as the transition target');
r = complete('scheme', `${M} (transition |`);
check(r.labels.join() === 'idle,run', 'Scheme: state names as the transition source');
r = complete('scheme', `${M} (transition idle run (when |`);
check(r.labels.includes('speed') && !r.labels.includes('idle'), 'Scheme: variables, not states, in a trigger');
r = complete('scheme', '(device (machine m (initial i|');
check(r.result === null, 'Scheme: nothing to offer gives no result');
r = complete('scheme', '(machine m (initial a) (var n-2x 0) (state a (on-tick (set! n-|');
check(r.labels.join() === 'n-2x', 'Scheme: dashes and digits in names');
r = complete('scheme', '(define-action ramp (param step 1) (var seen 0) (set! seen (+ seen st|');
check(r.labels.includes('step') && r.labels.includes('seen') && r.labels.includes('self'), 'Scheme: define-action params, vars and self');
check(r.result.options.find((o) => o.label === 'step').detail === 'param of (define-action ramp)', 'Scheme: param detail');
r = complete('scheme', '(device (holding 0 (on-read (var n 0) (set! self (+ n |');
check(r.labels.includes('n') && r.labels.includes('self'), 'Scheme: inline on-read var and self');
r = complete('scheme', '(device (machine m (initial a) (var n 0) (state a) (on-write (holding 0) (set! |');
check(r.labels.includes('n') && !r.labels.includes('self'), 'Scheme: machine on-write has no self');
r = complete('scheme', `${M} (state s3))\n(machine other (initial a) (var o 0) (state a (on-tick (set! |`);
check(r.labels.join() === 'o', 'Scheme: no leak from another machine');
r = complete('scheme', '(define-action a1 (param p 1) (set! self p))\n(machine m (initial a) (var v 0) (state a (on-tick (set! |');
check(r.labels.join() === 'v', 'Scheme: no leak from an action into a machine');
r = complete('scheme', `${M} (state s3)))\n(device (holding 0 (static 1)) (coil 0 (static |`);
check(r.result === null, 'Scheme: nothing at the top level');
r = complete('scheme', `${M} (state s2 (on-tick (set! (holding 0) "sp|`);
check(r.result === null, 'Scheme: nothing inside a string');
r = complete('scheme', `${M} (state s2 (on-tick ; sp|`);
check(r.result === null, 'Scheme: nothing inside a comment');
r = complete('scheme', `${M} (state s2 (on-tick (se|`);
check(!r.labels.includes('speed') && r.result.from === `${M} (state s2 (on-tick (`.length, 'Scheme: after ( the keys, as before');

r = complete('c', 'mogbus_device_set_v|');
check(r.labels.includes('mogbus_device_set_value') && r.labels.includes('MOGBUS_HOLDING'), 'C: functions and constants');
const set = r.result.options.find((o) => o.label === 'mogbus_device_set_value');
check(typeof set.apply === 'function' && /double value/.test(set.detail), 'C: a function inserts its parameters and shows its prototype');
r = complete('c', 'options.po|');
check(r.labels.includes('port') && !r.labels.includes('mogbus_create'), 'C: struct fields after a dot');

const CSRC = `#define LIMIT 10
#define SQ(x) ((x) * (x))
typedef struct node { int v; } node_t;
enum color { RED, GREEN = 2 };
int counter;
static const char *label = "x";
int helper(int a);
int later_global;
int work(int count, char *name, int (*cb)(int), int arr[]) {
	mogbus_ctx_t *ctx = NULL;
	char buf[8];
	int a, b = 2;
	{ int inner = 1; }
	for (int i = 0; i < 3; i++) { int body = i; |BODY| }
	|AFTER|
	int after_cursor;
}
int other(void) { int secret = 1; return secret; }
int helper(int a) { return a; }
`;
const at = (mark) => complete('c', CSRC.replace(/\|(\w+)\|/g, (m, n) => (n === mark ? '|' : '')));
r = at('AFTER');
check(['count', 'name', 'cb', 'arr', 'ctx', 'buf', 'a', 'b'].every((n) => r.labels.includes(n)), 'C scope: parameters and earlier locals, pointers, arrays and `int a, b`');
check(!r.labels.includes('after_cursor') && !r.labels.includes('inner') && !r.labels.includes('i') && !r.labels.includes('body'), 'C scope: no later local, closed block local or for variable');
check(!r.labels.includes('secret'), 'C scope: no local of another function');
check(['counter', 'label', 'helper', 'later_global', 'other', 'work', 'node_t', 'node', 'color', 'RED', 'GREEN', 'LIMIT', 'SQ'].every((n) => r.labels.includes(n)), 'C scope: globals, functions, typedefs, tags, enumerators and macros');
check(r.labels.includes('mogbus_device_set_value') && r.labels.includes('MOGBUS_HOLDING'), 'C scope: mogbus.h items are still offered');
check(r.result.options.find((o) => o.label === 'ctx').detail === 'mogbus_ctx_t * (local)' && r.result.options.find((o) => o.label === 'count').detail === 'int (param)', 'C scope: names carry their declared type');
r = at('BODY');
check(r.labels.includes('i') && r.labels.includes('body') && r.labels.includes('buf') && !r.labels.includes('after_cursor'), 'C scope: the for variable and body locals inside the loop');
r = complete('c', 'int g;\nint f(int p) { int q = 1; fo| }');
check(r.labels.includes('p') && r.labels.includes('q') && r.labels.includes('g') && !r.labels.includes('fo'), 'C scope: the identifier being typed is not offered as itself');
r = complete('c', 'int f(int a) { int b = 1; |');
check(r.labels.includes('a') && r.labels.includes('b'), 'C scope: an unfinished function still sees its names');
r = complete('c', 'int f(int a) { // a|\n}');
check(r.result === null, 'C scope: nothing inside a comment');
r = complete('c', 'int f(void) { const char *s = "mog|"; }');
check(r.result === null, 'C scope: nothing inside a string');
r = complete('c', 'int f(void) { mogbus_server_options_t opts; mogbus_ctx_t *ctx; opts.|');
check(r.labels.includes('port') && !r.labels.includes('retries') && !r.labels.includes('mogbus_create'), 'C scope: only the fields of the local\'s mogbus struct type');

r = complete('python', 'import mogbus\nctx = mogbus.Context()\ndev = ctx.add_device(1)\ndev.add_p|');
check(r.labels.includes('add_point') && r.result.options.every((o) => o.detail.startsWith('Device.')), 'Python: dev = ctx.add_device() gives Device members');
r = complete('python', 'import mogbus\nc = mogbus.Client("tcp")\nc.read_h|');
check(r.labels.includes('read_holding_registers') && r.result.options.every((o) => o.detail.startsWith('Client.')), 'Python: c = mogbus.Client() gives Client members');
r = complete('python', 'mogbus.Cl|');
check(r.labels.includes('Client') && r.labels.includes('Context'), 'Python: package names after mogbus.');

console.log('playground editor test passed');
