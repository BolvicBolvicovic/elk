// Playground node list test: the pure functions of website/playground/js/nodes.js.
// Run by `make playground` next to the editor test.

import { checkName, rename, move, pack, unpack, encode, decode, full, LIMITS, NAME_MAX } from '../../website/playground/js/nodes.js';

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

console.log('playground nodes test passed');
