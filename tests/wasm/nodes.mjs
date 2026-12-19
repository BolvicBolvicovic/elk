// Playground node list test: the pure functions of website/playground/js/nodes.js.
// Run by `make playground` next to the editor test.

import { checkName, rename, move, copyName, pack, unpack, encode, decode, full, hint, fileName, exportNode, exportAll, importFile, LIMITS, NAME_MAX } from '../../website/playground/js/nodes.js';

function check(ok, what) {
	console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
	if (!ok) process.exit(1);
}

const list = () => [
	{ id: 1, lang: 'scheme', name: 'config', source: '' },
	{ id: 2, lang: 'c', name: 'device', source: '' },
];

let nodes = list();
let r = rename(nodes, 2, '  pump  ');
check(r.name === 'pump' && nodes[1].name === 'pump', 'rename: the name is trimmed and kept');
r = rename(nodes, 2, 'pump');
check(r.name === 'pump', 'rename: the same name is accepted for its own node');
r = rename(nodes, 2, '   ');
check(r.name === null && nodes[1].name === 'pump' && r.why !== '', 'rename: an empty name is refused, with a reason');
r = rename(nodes, 2, 'config');
check(r.name === null && nodes[1].name === 'pump', 'rename: the name of another node is refused');
r = rename(nodes, 2, 'x'.repeat(NAME_MAX + 1));
check(r.name === null && nodes[1].name === 'pump', 'rename: a name over the cap is refused');
r = rename(nodes, 2, 'x'.repeat(NAME_MAX));
check(r.name !== null, 'rename: a name at the cap is kept');
r = rename(nodes, 9, 'other');
check(r.name === 'other' && nodes.every((n) => n.name !== 'other'), 'rename: an unknown node changes nothing');
check(checkName(list(), 1, 'a.scm').name === 'a.scm', 'checkName: dots are fine');

const names = (l) => l.map((n) => n.name).join();
nodes = [1, 2, 3, 4].map((id) => ({ id, lang: 'c', name: `n${id}`, source: '' }));
check(move(nodes, 0, 1) && names(nodes) === 'n2,n1,n3,n4', 'move: one step right');
check(move(nodes, 3, 0) && names(nodes) === 'n4,n2,n1,n3', 'move: last to first');
check(move(nodes, 0, 3) && names(nodes) === 'n2,n1,n3,n4', 'move: first to last');
check(!move(nodes, 2, 2) && !move(nodes, -1, 0) && !move(nodes, 0, -1) && !move(nodes, 0, 4) && !move(nodes, 4, 0) && names(nodes) === 'n2,n1,n3,n4',
	'move: the same index or one outside the list changes nothing');
check(!move([], 0, 0) && nodes.length === 4, 'move: an empty list');

const sample = [
	{ id: 1, lang: 'scheme', name: 'config', source: '(device "é ☃")\n' },
	{ id: 2, lang: 'c', name: 'pump (2)', source: 'int x = 1;\n'.repeat(500) },
	{ id: 3, lang: 'python', name: 'client', source: '' },
];
const strip = (l) => JSON.stringify(l.map(({ lang, name, source }) => ({ lang, name, source })));
check(JSON.stringify(unpack(pack(sample))) === strip(sample), 'pack: unpack gives the nodes back, without the ids');
const link = await encode(sample);
check(/^[A-Za-z0-9_-]+$/.test(link), 'encode: base64url only');
check(link.length < pack(sample).length, 'encode: the link is deflated');
check(JSON.stringify(await decode(link)) === strip(sample), 'decode: a link gives the nodes back');

const bad = (v) => JSON.stringify({ v: 1, nodes: [{ lang: 'c', name: 'a', source: '' }], ...v });
check(unpack('not json') === null && unpack('null') === null && unpack('') === null && unpack(null) === null, 'unpack: not JSON');
check(unpack(bad({ v: 2 })) === null && unpack(bad({ v: undefined })) === null, 'unpack: an unknown or missing version');
check(unpack(bad({ nodes: [] })) === null && unpack(bad({ nodes: 'x' })) === null, 'unpack: no nodes');
check(unpack(bad({ nodes: Array.from({ length: LIMITS.nodes + 1 }, (_, i) => ({ lang: 'c', name: `n${i}`, source: '' })) })) === null, 'unpack: too many nodes');
check(unpack(bad({ nodes: [{ lang: 'ruby', name: 'a', source: '' }] })) === null, 'unpack: an unknown language');
check(unpack(bad({ nodes: [{ lang: 'c', name: 'a', source: 3 }] })) === null, 'unpack: a source that is not text');
check(unpack(bad({ nodes: [{ lang: 'c', name: '', source: '' }] })) === null, 'unpack: an empty name');
check(unpack(bad({ nodes: [{ lang: 'c', name: 'a', source: '' }, { lang: 'c', name: 'a', source: '' }] })) === null, 'unpack: two nodes with the same name');
check(unpack(bad({ nodes: [{ lang: 'c', name: 'a', source: 'x'.repeat(LIMITS.source + 1) }] })) === null, 'unpack: sources over the cap');

check(await decode('') === null && await decode('!!!') === null && await decode('AAAA') === null, 'decode: garbage');
check(await decode(link.slice(0, link.length >> 1)) === null, 'decode: a truncated link');
check(await decode(link.replace(/.$/, link.endsWith('A') ? 'B' : 'A').slice(0, -3)) === null, 'decode: a damaged link');
const bomb = await encode([{ lang: 'c', name: 'a', source: 'a'.repeat(LIMITS.inflated * 4) }]);
check(bomb.length < 10000 && await decode(bomb) === null, 'decode: a link that inflates past the cap is refused');
check(await decode(await encode([{ lang: 'c', name: 'a', source: 'a'.repeat(1000) }])) !== null, 'decode: a small repetitive link is fine');

check(!full(Array.from({ length: LIMITS.nodes - 1 }, () => ({}))) && full(Array.from({ length: LIMITS.nodes }, () => ({}))), 'full: room for a node up to the limit, none at it');

const dev = { id: 1, lang: 'c', name: 'pump station', source: 'const elk_options_t* setup(void) { return 0; }\nvoid loop(elk_t* c) {}\n' };
const cli = { id: 2, lang: 'python', name: '../client', source: 'def loop(ctx):\n    pass\n' };
const cfg = { id: 3, lang: 'scheme', name: '.scm', source: '(device)\n' };
check(fileName(dev) === 'pump_station.c' && fileName(cli) === 'client.py' && fileName(cfg) === 'scm.scm', 'fileName: safe characters, the extension of the language');
check(fileName({ name: '...', lang: 'c' }) === 'node.c', 'fileName: nothing left gives node');
for (const n of [dev, cli, cfg]) {
	const h = hint(n);
	const c = { scheme: ';', c: '//', python: '#' }[n.lang];
	check(h.endsWith('\n\n') && h.trimEnd().split('\n').every((l) => l.startsWith(c)), `hint: ${n.lang} is all comment lines`);
}
check(hint(cfg).includes('elk --config FILE') && hint(cfg).includes('--web'), 'hint: Scheme runs with elk --config');
check(hint(dev).includes('elk_build(setup(), &ctx)') && hint(dev).includes('elk_step(ctx, 1000)') && hint(dev).includes('lib/libelk.a'), 'hint: a C node with setup() builds and steps');
check(hint({ ...dev, source: 'void loop(elk_t* c) {}' }).includes('loop(NULL)') && !hint({ ...dev, source: 'void loop(elk_t* c) {}' }).includes('elk_build'), 'hint: a C client has no build');
check(hint({ ...cli, source: 'def setup():\n    return 1\n' }).includes('elk.Context.build(setup())') && hint(cli).includes('ctx = None') && hint(cli).includes('ELK_LIB='), 'hint: Python with and without setup()');

for (const n of [dev, cli, cfg]) {
	const out = exportNode(n);
	const back = importFile([], out.file, out.text);
	check(back.nodes?.length === 1 && back.nodes[0].source === n.source && back.nodes[0].lang === n.lang, `import: ${n.lang} export comes back with its source and no header`);
}
check(importFile([], 'plain.c', 'int x;\n').nodes[0].source === 'int x;\n', 'import: a file without the header is kept whole');
check(importFile([], 'A.PY', 'x = 1').nodes[0].lang === 'python', 'import: the extension is not case sensitive');
r = importFile([dev], 'pump_station.c', 'int y;');
check(r.nodes[0].name === 'pump_station' && importFile([{ name: 'pump_station' }], 'pump_station.c', '').nodes[0].name === 'pump_station (2)', 'import: the name comes from the file and is made unique');
check(importFile([], 'x.txt', '').why.includes('.scm') && importFile([], 'noext', '').nodes === undefined, 'import: another extension is refused with the list');
check(importFile([], 'big.c', 'x'.repeat(LIMITS.source + 1)).why.includes('too large'), 'import: a file over the cap is refused');
const all = [dev, cli, cfg];
const bundle = exportAll(all);
check(bundle.file === 'elk-playground.json' && importFile([], bundle.file, bundle.text).nodes.length === 3, 'import: a bundle gives every node');
r = importFile([{ name: 'client' }, { name: 'pump station' }], bundle.file, bundle.text);
check(r.nodes.map((n) => n.name).join() === 'pump station (2),../client,.scm', 'import: a bundle renames only the names already taken');
check(importFile([], 'b.json', '{"v":2}').why.includes('not a playground'), 'import: a json that is not a bundle');
check(importFile(Array.from({ length: LIMITS.nodes }, (_, i) => ({ name: `n${i}` })), 'a.c', '').why.includes('At most'), 'import: the node count stays under the cap');

check(hint({ ...dev, source: 'const elk_options_t* setup(void) { return 0; }' }).includes('ELK_OK) {}') && !hint({ ...dev, source: 'const elk_options_t* setup(void) { return 0; }' }).includes('loop(ctx)'),
	'hint: a C node without loop() does not call it');
check(hint({ ...cli, source: 'def setup(): pass' }).includes('no loop()') && hint(dev).includes('-lssl -lcrypto'), 'hint: Python without loop(), TLS libraries in the link line');

const commented = { lang: 'c', source: '/* no setup() here */\n// nor setup() here\nvoid loop(elk_t* ctx)\n{\n}\n' };
check(!hint(commented).includes('elk_build') && hint(commented).includes('loop(NULL)'), 'hint: a setup() in a comment is not a definition, a loop() on its own line is');
check(!hint({ lang: 'python', source: '"""has no setup()."""\ndef loop(ctx):\n    pass\n' }).includes('Context.build'), 'hint: a setup() in a Python docstring is not a definition');

check(copyName([{ name: 'pump' }], 'pump') === 'pump (2)' && copyName([{ name: 'pump' }, { name: 'pump (2)' }], 'pump') === 'pump (3)', 'copyName: the first number not taken');
check(copyName([{ name: 'pump (2)' }], 'pump (2)') === 'pump (3)', 'copyName: a numbered name numbers from its base');
const long = 'x'.repeat(NAME_MAX);
check(copyName([{ name: long }], long) === `${'x'.repeat(NAME_MAX - 4)} (2)`, 'copyName: the base is cut to fit the cap');
check(checkName([], 0, copyName([], long)).name !== null, 'copyName: the result is a valid name');

console.log('playground nodes test passed');
