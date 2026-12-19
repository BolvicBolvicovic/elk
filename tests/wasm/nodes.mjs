// Playground node list test: the pure functions of website/playground/js/nodes.js.
// Run by `make playground` next to the editor test.

import { checkName, rename, move, NAME_MAX } from '../../website/playground/js/nodes.js';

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

console.log('playground nodes test passed');
