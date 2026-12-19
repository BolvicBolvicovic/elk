// The code editor: CodeMirror (../codemirror.js, bundled by `make playground`) with completions
// from ../completions.json, generated from elk.h, the Python package and the config reference.
// One editor state per node, so each keeps its own undo history.

import * as CM from '../codemirror.js';
import { fetchBytes } from './elk.js';
import { cmKey } from './shortcuts.js';

let data = { c: [], python: [], scheme: [] };
export const ready = fetchBytes('completions.json').then((b) => { data = JSON.parse(new TextDecoder().decode(b)); });

// The completion info panel: brief, syntax or signature, and the doc page when there is one.
function info(item) {
	return () => {
		const div = document.createElement('div');
		div.className = 'pg-doc';
		if (item.syntax) div.append(Object.assign(document.createElement('pre'), { textContent: item.syntax }));
		if (item.info) div.append(Object.assign(document.createElement('p'), { textContent: item.info }));
		if (item.url) div.append(Object.assign(document.createElement('a'), { href: item.url, target: '_blank', textContent: 'Reference' }));
		return div;
	};
}

const option = (item, extra = {}) => ({ label: item.label, type: item.type ?? 'keyword', detail: item.detail, info: info(item), ...extra });

// Scheme scanner over the text before the cursor: the stack of open forms, each with the names it
// declares (`(var n 0)`, `(param n 0)`, the states of a machine) and the number of arguments seen
// so far, and whether the end falls inside a string or a comment.
const SCOPES = ['machine', 'define-action', 'on-read', 'on-write'];
const ATOM = /[^\s()";]+/y;

function schemeScan(text) {
	const forms = [];
	let inside = null;
	for (let i = 0; i < text.length; i++) {
		const top = forms.at(-1);
		switch (text[i]) {
		case ';': {
			const end = text.indexOf('\n', i);
			if (end < 0) inside = 'comment';
			i = end < 0 ? text.length : end;
		} break;
		case '"': {
			while (++i < text.length && text[i] !== '"') {
				if (text[i] === '\\') i++;
			}
			if (i >= text.length) inside = 'string';
		} break;
		case '(': {
			const m = /^\(([a-z0-9-]*)(?:[ \t\r\n]+([a-z][a-z0-9-]*))?/.exec(text.slice(i, i + 96));
			if (top) top.args++;
			if (top && SCOPES.includes(top.head) && m[2] && (m[1] === 'var' || m[1] === 'param')) top.names.push({ name: m[2], kind: m[1] });
			if (top?.head === 'machine' && m[1] === 'state' && m[2]) top.states.push(m[2]);
			forms.push({ head: m[1], name: m[2], parent: top?.head, args: 0, names: [], states: [] });
			i += m[1].length;
		} break;
		case ')': forms.pop(); break;
		default: {
			if (/\s/.test(text[i])) break;
			ATOM.lastIndex = i;
			ATOM.exec(text);
			i = ATOM.lastIndex - 1;
			if (top) top.args++;
		}
		}
	}
	return { forms, inside };
}

// The user-defined names visible in the innermost form: variables and params of the enclosing
// machine, action or inline body, `self`, and (where a state is expected) the machine's states.
function schemeNames(forms) {
	const top = forms.at(-1);
	const label = (f) => `(${f.head}${f.name ? ` ${f.name}` : ' ...'})`;
	switch (top?.head) {
	case undefined:
	case 'var':
	case 'param':
	case 'machine':
	case 'define-action':
	case 'state': {
		return [];
	} break;
	case 'initial':
	case 'transition': {
		const machine = forms.findLast((f) => f.head === 'machine');
		if (!machine || top.args >= (top.head === 'initial' ? 1 : 2)) return [];
		return machine.states.map((name) => ({ label: name, type: 'constant', detail: `state of ${label(machine)}` }));
	} break;
	default: {
		const out = [];
		for (const f of forms.filter((f) => SCOPES.includes(f.head))) {
			for (const n of f.names) out.push({ label: n.name, type: 'variable', detail: `${n.kind} ${n.kind === 'var' ? 'in' : 'of'} ${label(f)}` });
			if (f.head !== 'machine' && f.parent !== 'machine') out.push({ label: 'self', type: 'variable', detail: `the point of ${label(f)}` });
		}
		return out;
	} break;
	}
}

// Scheme: the keys valid inside the form around the cursor ("(ramp" inside "(holding ...)"), and
// on a bare symbol the user-defined names in scope.
function schemeSource(ctx) {
	const word = ctx.matchBefore(/\([a-z0-9-]*/);
	if (!word) {
		const sym = ctx.matchBefore(/[^\s()";]+/);
		if (!sym && !ctx.explicit) return null;
		const from = sym ? sym.from : ctx.pos;
		const { forms, inside } = schemeScan(ctx.state.doc.sliceString(0, from));
		if (inside) return null;
		const seen = new Set();
		const options = schemeNames(forms).filter((o) => !seen.has(o.label) && seen.add(o.label));
		return options.length ? { from, options, validFor: /^[^\s()";]*$/ } : null;
	}
	if (word.from === word.to && !ctx.explicit) return null;
	const forms = schemeScan(ctx.state.doc.sliceString(0, word.from)).forms.map((f) => f.head);
	const parent = forms.at(-1) ?? '';
	const seen = new Set();
	const options = data.scheme.filter((k) => k.parents.includes(parent) && !seen.has(k.label) && seen.add(k.label))
		.map((k) => option(k, { type: 'property', detail: parent ? `in (${parent} ...)` : 'top level' }));
	return { from: word.from + 1, options, validFor: /^[a-z0-9 -]*$/ };
}

// C names in scope at a position, from the Lezer tree: file scope (functions anywhere, the rest
// declared before the cursor), the parameters of the enclosing function, and the declarations of
// every enclosing block before the cursor.
const C_DECL = new Set(['Identifier', 'InitDeclarator', 'PointerDeclarator', 'ArrayDeclarator', 'FunctionDeclarator',
	'ParenthesizedDeclarator', 'ReferenceDeclarator']);
const C_TAGGED = new Set(['StructSpecifier', 'UnionSpecifier', 'EnumSpecifier']);
const C_SKIPPED = /^(?:LineComment|BlockComment|String|RawString|CharLiteral|ConcatenatedString|SystemLibString)$/;

// The name inside a declarator with its pointer depth and function declarator, or null.
function cDeclared(node) {
	let stars = 0, fn = null;
	while (node) {
		switch (node.name) {
		case 'Identifier':
		case 'TypeIdentifier': return { id: node, stars, fn: fn?.firstChild?.name === 'Identifier' ? fn : null };
		case 'PointerDeclarator': stars++; break;
		case 'FunctionDeclarator': fn ??= node; break;
		default: break;
		}
		node = node.firstChild;
		while (node && !C_DECL.has(node.name) && node.name !== 'TypeIdentifier') node = node.nextSibling;
	}
	return null;
}

function cNames(state, pos) {
	const end = state.doc.length;
	const text = (n) => state.doc.sliceString(n.from, n.to);
	const tree = CM.ensureSyntaxTree(state, end, 50) ?? CM.syntaxTree(state);
	const names = new Map();
	const put = (id, type, detail, base = '', anywhere = false) => {
		if (id.from <= pos && pos <= id.to) return;
		if (id.to < pos || anywhere) names.set(text(id), { label: text(id), type, detail, base });
	};

	// The tag and enumerators a struct, union or enum specifier declares.
	const tags = (spec) => {
		for (let t = spec.firstChild; t; t = t.nextSibling) {
			if (t.name === 'TypeIdentifier') put(t, 'type', spec.name === 'EnumSpecifier' ? 'enum' : 'struct');
			if (t.name !== 'EnumeratorList') continue;
			for (let e = t.firstChild; e; e = e.nextSibling) {
				if (e.name === 'Enumerator') put(e.firstChild, 'constant', 'enumerator');
			}
		}
	};

	// A Declaration, TypeDefinition or ParameterDeclaration; `where` is "param", "local" or "".
	const declare = (node, where, fnAnywhere) => {
		let typed = false;
		let first = null;
		const found = [];
		for (let c = node.firstChild; c; c = c.nextSibling) {
			if (C_TAGGED.has(c.name)) {
				typed = true;
				tags(c);
			} else if (C_DECL.has(c.name) || (c.name === 'TypeIdentifier' && typed)) {
				first ??= c;
				found.push(c);
			} else if (c.name === 'TypeIdentifier' || c.name === 'PrimitiveType' || c.name === 'SizedTypeSpecifier') typed = true;
		}
		if (!first) return;
		const base = text({ from: node.from, to: first.from }).replace(/^typedef\s+/, '').replace(/\s+/g, ' ').trim();
		for (const d of found) {
			const decl = cDeclared(d);
			if (!decl) continue;
			const type = `${base}${decl.stars ? ` ${'*'.repeat(decl.stars)}` : ''}`;
			if (node.name === 'TypeDefinition') put(decl.id, 'type', 'typedef');
			else if (decl.fn) put(decl.id, 'function', `${type} ${text(decl.fn).replace(/\s+/g, ' ')}`.slice(0, 80), '', fnAnywhere);
			else put(decl.id, 'variable', where ? `${type} (${where})` : type, base);
		}
	};

	const declaratorOf = (node) => {
		let d = node.firstChild;
		while (d && !C_DECL.has(d.name)) d = d.nextSibling;
		return d;
	};

	const scan = (scope) => {
		for (let c = scope.firstChild; c; c = c.nextSibling) {
			switch (c.name) {
			case 'Declaration':
			case 'TypeDefinition': declare(c, scope.name === 'Program' ? '' : 'local', scope.name === 'Program'); break;
			case 'StructSpecifier':
			case 'UnionSpecifier':
			case 'EnumSpecifier': tags(c); break;
			case 'FunctionDefinition': {
				const d = scope.name === 'Program' ? declaratorOf(c) : null;
				const decl = d && cDeclared(d);
				if (decl) put(decl.id, 'function', `${text({ from: c.from, to: d.from }).trim()} ${text(decl.fn ?? decl.id)}`.replace(/\s+/g, ' ').slice(0, 80), '', true);
			} break;
			case 'PreprocDirective': {
				const name = c.firstChild?.nextSibling;
				if (scope.name !== 'Program' || c.firstChild?.name !== '#define' || name?.name !== 'Identifier') break;
				put(name, state.doc.sliceString(name.to, name.to + 1) === '(' ? 'function' : 'constant', 'macro');
			} break;
			default: break;
			}
		}
	};

	let scope = tree.topNode;
	for (;;) {
		scan(scope);
		if (scope.name === 'FunctionDefinition') {
			const list = cDeclared(declaratorOf(scope))?.fn?.getChild('ParameterList');
			for (let p = list?.firstChild; p; p = p.nextSibling) {
				if (p.name === 'ParameterDeclaration') declare(p, 'param', false);
			}
		}
		let next = scope.firstChild;
		while (next && !(next.from < pos && (pos < next.to || (next.to === end && state.doc.sliceString(next.to - 1, end) !== '}')))) next = next.nextSibling;
		if (!next) break;
		scope = next;
	}
	return names;
}

// C: functions (inserted with their parameters as placeholders), types, constants; struct fields
// after `.` or `->`.
function cSource(ctx) {
	const skipped = CM.syntaxTree(ctx.state).resolve(ctx.pos, -1);
	if (C_SKIPPED.test(skipped.name) && (/Comment$/.test(skipped.name) || ctx.pos < skipped.to)) return null;
	const word = ctx.matchBefore(/[A-Za-z_]\w*/);
	const member = ctx.matchBefore(/(\.|->)\w*/);
	if (member) {
		// The owner is a plain name (`opts.`); after `a[0].` or `f()->` every field is offered.
		const owner = /(\w+)\s*$/.exec(ctx.state.doc.sliceString(Math.max(0, member.from - 64), member.from))?.[1];
		const type = owner && /\belk_\w+_t\b/.exec(cNames(ctx.state, member.from).get(owner)?.base ?? '')?.[0];
		let fields = data.c.filter((i) => i.type === 'property');
		if (fields.some((i) => i.detail === type)) fields = fields.filter((i) => i.detail === type);
		return { from: member.to - (member.text.match(/\w*$/)[0].length), options: fields.map((i) => option(i)), validFor: /^\w*$/ };
	}
	if (!word && !ctx.explicit) return null;
	const mine = [...cNames(ctx.state, ctx.pos).values()].map((n) => ({ label: n.label, type: n.type, detail: n.detail, boost: 10 }));
	const own = new Set(mine.map((n) => n.label));
	const options = data.c.filter((i) => i.type !== 'property' && !own.has(i.label)).map((i) => {
		if (i.type !== 'function') return option(i);
		const params = i.params === 'void' ? [] : i.params.split(',').map((p) => p.trim().match(/(\w+)(\[\])?$/)?.[1] ?? 'arg');
		return CM.snippetCompletion(`${i.label}(${params.map((p) => `\${${p}}`).join(', ')})`, option(i));
	});
	return { from: word ? word.from : ctx.pos, options: [...mine, ...options], validFor: /^\w*$/ };
}

// Python: after `elk.` the package's names; after `x.` the members of x's class, guessed from
// `x = ...` assignments (`dev = ctx.add_device(...)` gives a Device) and usual names.
const GUESS = { ctx: 'Context', context: 'Context', dev: 'Device', device: 'Device', client: 'Client', server: 'Endpoint',
	srv: 'Endpoint', access: 'Access' };

// The scopes of a Python document, built from the Lezer tree: each has the names bound in it
// (parameters, assignment targets, def/class names, imports, for/with/except targets, walrus) and
// the text of their assignments, to guess classes. `visible` is the chain at `pos`, innermost
// first, without the class bodies the position is not directly in (Python does not see them).
function pythonScopes(state, pos) {
	const tree = CM.ensureSyntaxTree(state, state.doc.length, 100) ?? CM.syntaxTree(state);
	const doc = state.doc;
	const text = (n) => doc.sliceString(n.from, n.to);
	const kids = (n) => { const out = []; for (let c = n.firstChild; c; c = c.nextSibling) out.push(c); return out; };
	const root = { kind: 'module', from: 0, to: doc.length, names: new Map(), parent: null };
	const scopes = [root];
	const open = (kind, parent, from, to, node) => {
		const s = { kind, from, to, names: new Map(), parent, indent: /^\s*/.exec(doc.lineAt(node.from).text)[0].length };
		scopes.push(s);
		return s;
	};
	const LOCAL = { module: 'global', function: 'local', lambda: 'local', comp: 'local', class: 'class' };
	const bind = (scope, node, type, detail, extra = {}) => {
		const name = text(node);
		let b = scope.names.get(name);
		if (!b) scope.names.set(name, b = { type, detail: detail ?? LOCAL[scope.kind], rhs: [], ann: null, sites: [] });
		else if (type !== 'variable' && b.type === 'variable' && b.detail !== 'param') b.type = type;
		if (extra.rhs) b.rhs.push(extra.rhs);
		if (extra.ann) b.ann = extra.ann;
		b.sites.push(node.from);
	};
	const target = (scope, node, extra = {}) => {
		switch (node.name) {
		case 'VariableName': { bind(scope, node, 'variable', null, extra); } break;
		case 'TupleExpression':
		case 'ParenthesizedExpression':
		case 'ArrayExpression': { for (const c of kids(node)) target(scope, c); } break;
		default: break;
		}
	};
	const annotation = (k, i) => (k[i + 1]?.name === 'TypeDef' ? text(k[i + 1]).replace(/^:\s*/, '') : null);
	const params = (scope, list) => {
		const k = kids(list);
		k.forEach((c, i) => {
			if (c.name === 'VariableName' && k[i - 1]?.name !== 'AssignOp') bind(scope, c, 'variable', 'param', { ann: annotation(k, i) });
		});
	};
	const forTargets = (scope, node) => {
		let on = false;
		for (const c of kids(node)) {
			if (c.name === 'for') on = true;
			else if (c.name === 'in') on = false;
			else if (on) target(scope, c);
		}
	};
	const walk = (node, scope) => {
		let inner = scope;
		const k = kids(node);
		switch (node.name) {
		case 'AssignStatement': {
			const last = k.map((c) => c.name).lastIndexOf('AssignOp');
			const multi = k.some((c) => c.name === ',');
			const rhs = last >= 0 && !multi ? doc.sliceString(k[last].to, node.to).trim() : null;
			k.slice(0, last >= 0 ? last : 1).forEach((c, i) => target(scope, c, { rhs, ann: annotation(k, i) }));
		} break;
		case 'UpdateStatement': { target(scope, k[0]); } break;
		case 'NamedExpression': {
			let s = scope;
			while (s.kind === 'comp') s = s.parent;
			target(s, k[0]);
		} break;
		case 'ImportStatement': {
			const from = k[0].name === 'from';
			let seg = [];
			const flush = () => {
				const names = seg.filter((c) => c.name === 'VariableName');
				const alias = seg.some((c) => c.name === 'as');
				if (names.length) bind(scope, alias ? names[names.length - 1] : names[0], from ? 'variable' : 'module', 'import');
				seg = [];
			};
			for (const c of k.slice(k.findIndex((x) => x.name === 'import') + 1)) {
				if (c.name === ',') flush(); else seg.push(c);
			}
			flush();
		} break;
		case 'ForStatement': { forTargets(scope, node); } break;
		case 'WithStatement':
		case 'TryStatement': { k.forEach((c, i) => { if (c.name === 'as' && k[i + 1]) target(scope, k[i + 1]); }); } break;
		case 'FunctionDefinition': {
			const name = k.find((c) => c.name === 'VariableName');
			const list = k.find((c) => c.name === 'ParamList');
			if (name) bind(scope, name, 'function', null);
			inner = open('function', scope, (list ?? node).from, node.to, node);
			if (list) params(inner, list);
		} break;
		case 'ClassDefinition': {
			const name = k.find((c) => c.name === 'VariableName');
			if (name) bind(scope, name, 'class', null);
			inner = open('class', scope, name ? name.to : node.from, node.to, node);
		} break;
		case 'LambdaExpression': {
			inner = open('lambda', scope, node.from, node.to, node);
			const list = k.find((c) => c.name === 'ParamList');
			if (list) params(inner, list);
		} break;
		default: {
			if (/Comprehension/.test(node.name)) {
				inner = open('comp', scope, node.from, node.to, node);
				forTargets(inner, node);
			}
		} break;
		}
		for (const c of k) walk(c, inner);
	};
	walk(tree.topNode, root);

	// An indentation-only line at or left of a def/class's own indent is outside it, one deeper is
	// inside even past its last token (the line being typed in).
	const line = doc.lineAt(pos);
	const before = doc.sliceString(line.from, pos);
	const blank = /^\s*$/.test(before) && /^\s*$/.test(line.text.slice(before.length));
	const inside = (s) => (s.kind === 'comp' || s.kind === 'lambda' || !blank || line.number === doc.lineAt(s.from).number
		? pos >= s.from && pos <= s.to
		: before.length > s.indent && pos >= s.from && /^\s*$/.test(doc.sliceString(Math.min(s.to, pos), pos)));
	let at = root;
	for (const s of scopes) if (inside(s) && s.from >= at.from) at = s;
	const visible = [];
	for (let s = at; s; s = s.parent) if (s.kind !== 'class' || s === at) visible.push(s);
	return { tree, visible };
}

// The class of a name as seen from the scopes `visible`: its annotation, else what it is assigned.
function pythonClass(visible, name, depth = 0) {
	if (depth > 4) return null;
	const b = visible.find((s) => s.names.has(name))?.names.get(name);
	const isClass = (c) => data.python.some((i) => i.type === 'class' && i.label === c);
	let cls = null;
	const ann = b?.ann?.match(/^(?:elk\.)?(\w+)$/)?.[1];
	if (ann && isClass(ann)) cls = ann;
	for (const rhs of b?.rhs ?? []) {
		const m = rhs.match(/^(?:elk\.)?(\w+)(?:\.(\w+))?\(/);
		if (!m) continue;
		if (!m[2]) cls = isClass(m[1]) ? m[1] : cls;
		else {
			const owner = pythonClass(visible, m[1], depth + 1) ?? GUESS[m[1]];
			cls = data.python.find((i) => i.label === m[2] && (!owner || i.cls === owner))?.returns ?? cls;
		}
	}
	return cls ?? GUESS[name] ?? null;
}

function pythonSource(ctx) {
	const { tree, visible } = pythonScopes(ctx.state, ctx.pos);
	if (/^(String|FormatString|Comment)$/.test(tree.resolveInner(ctx.pos, -1).name)) return null;
	const member = ctx.matchBefore(/(\w+)\.\w*/);
	if (member) {
		const [owner] = member.text.split('.');
		const from = member.from + owner.length + 1;
		if (owner === 'elk') return { from, options: data.python.filter((i) => i.module).map((i) => option(i)), validFor: /^\w*$/ };
		const cls = pythonClass(visible, owner);
		const known = data.python.filter((i) => i.cls && (!cls || i.cls === cls));
		const seen = new Set();
		return { from, options: known.filter((i) => !seen.has(i.label) && seen.add(i.label)).map((i) => option(i)), validFor: /^\w*$/ };
	}
	const word = ctx.matchBefore(/\w+/);
	if (!word && !ctx.explicit) return null;
	// User names first; the one being typed is not offered to itself.
	const mine = new Map();
	for (const s of visible) {
		for (const [name, b] of s.names) {
			if (mine.has(name) || b.sites.every((p) => p === word?.from)) continue;
			const cls = b.type === 'variable' ? pythonClass(visible, name) : null;
			mine.set(name, { label: name, type: b.type, detail: cls ? `${b.detail} (${cls})` : b.detail, boost: 10 });
		}
	}
	const pkg = data.python.filter((i) => i.module && !mine.has(i.label)).map((i) => option(i));
	return { from: word ? word.from : ctx.pos, options: [...mine.values(), ...pkg], validFor: /^\w*$/ };
}

// ---- signature help and the docs of a key -------------------------------------------------

// The call the cursor is inside, from the text before it: the callee, the receiver of a Python
// method, the index of the argument being typed (commas of this call only, none inside strings,
// comments or nested brackets), the text of that argument and where the "(" is. Null when the
// innermost open bracket is not a call.
export function callAt(lang, text) {
	const stack = [];
	for (let i = 0; i < text.length; i++) {
		const c = text[i];
		if (c === '"' || c === "'") {
			const triple = lang === 'python' && text.startsWith(c.repeat(3), i);
			const end = triple ? text.indexOf(c.repeat(3), i + 3) : -1;
			if (triple) { i = end < 0 ? text.length : end + 2; continue; }
			while (++i < text.length && text[i] !== c && text[i] !== '\n') {
				if (text[i] === '\\') i++;
			}
		} else if (lang === 'c' && text.startsWith('//', i)) {
			i = text.indexOf('\n', i) < 0 ? text.length : text.indexOf('\n', i);
		} else if (lang === 'c' && text.startsWith('/*', i)) {
			const end = text.indexOf('*/', i + 2);
			i = end < 0 ? text.length : end + 1;
		} else if (lang === 'python' && c === '#') {
			i = text.indexOf('\n', i) < 0 ? text.length : text.indexOf('\n', i);
		} else if (c === '(') {
			const m = /(?:(\w+)\s*\.\s*)?(\w+)\s*$/.exec(text.slice(Math.max(0, i - 80), i));
			stack.push({ open: i, callee: m?.[2], recv: m?.[1], index: 0, argFrom: i + 1 });
		} else if (c === '[' || c === '{') {
			stack.push({ open: i, callee: null });
		} else if (c === ')' || c === ']' || c === '}') {
			stack.pop();
		} else if (c === ',' && stack.length) {
			stack.at(-1).index++;
			stack.at(-1).argFrom = i + 1;
		}
	}
	const top = stack.at(-1);
	return top?.callee ? { ...top, arg: text.slice(top.argFrom) } : null;
}

// "a, void (*cb)(int, int), b" as ["a", "void (*cb)(int, int)", "b"]: commas inside brackets or
// strings do not split.
export function splitParams(text) {
	const out = [];
	let depth = 0;
	let from = 0;
	for (let i = 0; i < text.length; i++) {
		const c = text[i];
		if (c === '"' || c === "'") {
			while (++i < text.length && text[i] !== c) {
				if (text[i] === '\\') i++;
			}
		} else if (c === '(' || c === '[' || c === '{') depth++;
		else if (c === ')' || c === ']' || c === '}') depth--;
		else if (c === ',' && depth === 0) { out.push(text.slice(from, i).trim()); from = i + 1; }
	}
	const last = text.slice(from).trim();
	return last ? [...out, last] : out;
}

// The signature to show at `pos` of `state` in `lang` ("c" or "python"): { name, params, active,
// info }, or null when the cursor is not in the arguments of a call the completion data knows.
export function signatureAt(lang, state, pos) {
	if (lang !== 'c' && lang !== 'python') return null;
	const call = callAt(lang, state.doc.sliceString(0, pos));
	if (!call) return null;
	let item;
	let params;
	if (lang === 'c') {
		item = data.c.find((i) => i.type === 'function' && i.label === call.callee);
		params = item && (item.params === 'void' ? [] : splitParams(item.params ?? ''));
	} else {
		let cls = null;
		if (call.recv && call.recv !== 'elk') cls = pythonClass(pythonScopes(state, pos).visible, call.recv);
		const known = data.python.filter((i) => i.label === call.callee && (call.recv === 'elk' || !call.recv ? !i.cls : cls ? i.cls === cls : i.cls));
		item = known[0];
		const sig = item?.detail ?? '';
		params = item && splitParams(sig.slice(sig.indexOf('(') + 1, sig.lastIndexOf(')')));
	}
	if (!item) return null;
	let active = call.index;
	const kw = lang === 'python' && /^\s*(\w+)\s*=(?!=)/.exec(call.arg)?.[1];
	if (kw) active = params.findIndex((p) => p.split(/[=:\s]/)[0] === kw);
	else if (params.length && active >= params.length) active = params.length - 1;
	// A C parameter of an enum type: the constants it takes, from the data (`detail` of a constant is its enum).
	const type = lang === 'c' ? /\b(elk_\w+_t)\b/.exec(params[active] ?? '')?.[1] : null;
	const values = type ? data.c.filter((i) => i.type === 'constant' && i.detail === type && !/_COUNT$/.test(i.label)).map((i) => i.label) : [];
	return { name: item.cls ? `${item.cls}.${item.label}` : item.label, params, active, info: item.info ?? '', type, values };
}

const ENUM_SHOWN = 12;

// The tooltip of a signature: name(param, param), the active parameter bold, then the summary.
function signatureDom(sig) {
	const dom = document.createElement('div');
	dom.className = 'pg-doc pg-sig';
	const line = document.createElement('div');
	line.append(sig.name, '(');
	sig.params.forEach((p, i) => {
		if (i) line.append(', ');
		line.append(Object.assign(document.createElement(i === sig.active ? 'b' : 'span'), { textContent: p }));
	});
	line.append(')');
	dom.append(line);
	if (sig.info) dom.append(Object.assign(document.createElement('p'), { textContent: sig.info }));
	if (sig.values.length) {
		const shown = sig.values.slice(0, ENUM_SHOWN);
		const more = sig.values.length - shown.length;
		dom.append(Object.assign(document.createElement('p'), {
			className: 'pg-enum',
			textContent: `${sig.type}: ${shown.join(', ')}${more ? `, and ${more} more` : ''}`,
		}));
	}
	return { dom };
}

const signatureHelp = (lang) => {
	const tip = (state) => {
		const sig = signatureAt(lang, state, state.selection.main.head);
		if (!sig) return null;
		const open = callAt(lang, state.doc.sliceString(0, state.selection.main.head)).open;
		return { pos: open, above: true, strictSide: true, arrow: false, create: () => signatureDom(sig) };
	};
	return CM.StateField.define({
		create: tip,
		update: (value, tr) => (tr.docChanged || tr.selection ? tip(tr.state) : value),
		provide: (f) => CM.showTooltip.from(f),
	});
};

// The reference page of the Scheme key at `pos` (the name after a "(" or one of its arguments), or
// null: the entry of that name whose parents include the form around it, else the first entry.
export function docUrlAt(state, pos) {
	const text = state.doc.toString();
	let from = pos;
	let to = pos;
	while (from > 0 && /[A-Za-z0-9-]/.test(text[from - 1])) from--;
	while (to < text.length && /[A-Za-z0-9-]/.test(text[to])) to++;
	if (from === to) return null;
	const before = schemeScan(text.slice(0, from));
	if (before.inside) return null;
	const word = text.slice(from, to);
	const open = text[from - 1] === '(';
	const parent = (open ? schemeScan(text.slice(0, from - 1)) : before).forms.at(-1)?.head ?? '';
	const named = data.scheme.filter((k) => k.label === word);
	return (named.find((k) => k.parents.includes(parent)) ?? named[0])?.url ?? null;
}

const docJump = [
	CM.EditorView.domEventHandlers({
		mousedown(e, view) {
			if (!(e.ctrlKey || e.metaKey)) return false;
			const pos = view.posAtCoords({ x: e.clientX, y: e.clientY });
			const url = pos === null ? null : docUrlAt(view.state, pos);
			if (!url) return false;
			window.open(url, '_blank', 'noopener');
			return true;
		},
	}),
	CM.keymap.of([{
		key: cmKey('docs'),
		run(view) {
			const url = docUrlAt(view.state, view.state.selection.main.head);
			if (url) window.open(url, '_blank', 'noopener');
			return true;	// F1 is the browser's help otherwise
		},
	}]),
];

// The completion source and the language extensions of each language (exported for
// tests/wasm/editor.mjs).
export const sources = { scheme: schemeSource, c: cSource, python: pythonSource };

export const LANGS = {
	scheme: () => [CM.StreamLanguage.define(CM.scheme), CM.autocompletion({ override: [schemeSource] }), docJump],
	c: () => [CM.cpp(), CM.autocompletion({ override: [cSource] }), signatureHelp('c')],
	python: () => [CM.python(), CM.autocompletion({ override: [pythonSource] }), signatureHelp('python')],
};

// The code area is dark in both site themes (the --code-* and --tok-* colours of the docs' code
// blocks), so the editor, its completion popup and its tooltips use those colours in both. The popup
// follows nvim-cmp: label in the code colour with the typed part bold, the kind icon in the colour
// of its token, the detail (prototype, parent form) muted, the selected row a clear accent band.
const SELECTED = 'color-mix(in srgb, var(--accent) 38%, var(--code-bar))';
const theme = CM.EditorView.theme({
	'&': { height: '100%', background: 'var(--code-bg)', color: 'var(--code-fg)', fontSize: '.9rem' },
	'.cm-scroller': { fontFamily: 'var(--mono)', lineHeight: '1.5' },
	'.cm-content': { caretColor: 'var(--code-fg)' },
	'.cm-gutters': { background: 'var(--code-bg)', color: 'var(--tok-comment)', border: 'none' },
	'.cm-activeLine, .cm-activeLineGutter': { background: 'color-mix(in srgb, var(--code-line) 45%, transparent)' },
	'&.cm-focused .cm-cursor': { borderLeftColor: 'var(--code-fg)' },
	'&.cm-focused > .cm-scroller > .cm-selectionLayer .cm-selectionBackground, .cm-selectionBackground, ::selection':
		{ background: SELECTED },
	'.cm-matchingBracket, &.cm-focused .cm-matchingBracket': { background: 'var(--code-line)', outline: '1px solid var(--tok-comment)' },
	'.cm-selectionMatch': { background: 'var(--code-line)' },
	'.cm-panels': { background: 'var(--code-bar)', color: 'var(--code-fg)', borderColor: 'var(--code-line)' },
	'.cm-tooltip': {
		background: 'var(--code-bar)', color: 'var(--code-fg)', border: '1px solid var(--code-line)',
		borderRadius: '6px', boxShadow: '0 6px 20px rgba(0, 0, 0, .45)',
	},
	'.cm-tooltip a': { color: 'var(--tok-keyword)' },
	'.cm-tooltip.cm-tooltip-autocomplete > ul': { fontFamily: 'var(--mono)', maxHeight: '16em', minWidth: '18em', borderRadius: '6px' },
	'.cm-tooltip.cm-tooltip-autocomplete > ul > li': { padding: '2px 10px 2px 4px', lineHeight: '1.5' },
	'.cm-tooltip.cm-tooltip-autocomplete > ul > li[aria-selected]': {
		background: SELECTED, color: 'var(--code-fg)', boxShadow: 'inset 2px 0 0 var(--tok-keyword)',
	},
	'.cm-tooltip-autocomplete-disabled > ul > li[aria-selected]': { background: 'var(--code-line)' },
	'.cm-completionLabel': { color: 'var(--code-fg)' },
	'.cm-completionMatchedText': { textDecoration: 'none', fontWeight: '700', color: 'var(--tok-keyword)' },
	'.cm-completionDetail': { marginLeft: '1.2em', fontStyle: 'normal', fontSize: '.85em', color: 'var(--tok-comment)' },
	'.cm-completionIcon': { opacity: '1', width: '1.4em', paddingRight: '.4em', color: 'var(--tok-comment)' },
	'.cm-completionIcon-function, .cm-completionIcon-method': { color: 'var(--tok-fn)' },
	'.cm-completionIcon-property, .cm-completionIcon-variable': { color: 'var(--tok-attr)' },
	'.cm-completionIcon-keyword': { color: 'var(--tok-keyword)' },
	'.cm-completionIcon-constant, .cm-completionIcon-enum': { color: 'var(--tok-number)' },
	'.cm-completionIcon-type, .cm-completionIcon-class, .cm-completionIcon-interface': { color: 'var(--tok-string)' },
	'.cm-completionInfo': { padding: '6px 10px', maxWidth: '34rem' },
	'.cm-tooltip.cm-completionInfo': { borderRadius: '6px' },
	'.cm-diagnostic-error': { borderLeftColor: 'var(--warn-bd)' },
}, { dark: true });

// Token colours: the --tok-* palette of the docs' code blocks.
const t = CM.tags;
const highlight = CM.syntaxHighlighting(CM.HighlightStyle.define([
	{ tag: [t.comment, t.lineComment, t.blockComment], color: 'var(--tok-comment)', fontStyle: 'italic' },
	{ tag: [t.keyword, t.controlKeyword, t.operatorKeyword, t.definitionKeyword, t.moduleKeyword, t.modifier,
		t.processingInstruction, t.meta, t.self], color: 'var(--tok-keyword)' },
	{ tag: [t.string, t.special(t.string), t.character, t.regexp, t.escape], color: 'var(--tok-string)' },
	{ tag: [t.number, t.bool, t.null, t.atom, t.constant(t.variableName)], color: 'var(--tok-number)' },
	{ tag: [t.function(t.variableName), t.function(t.definition(t.variableName)), t.function(t.propertyName),
		t.macroName, t.standard(t.variableName)], color: 'var(--tok-fn)' },
	{ tag: [t.typeName, t.className, t.standard(t.typeName), t.namespace], color: 'var(--tok-attr)' },
	{ tag: [t.propertyName, t.attributeName, t.labelName], color: 'var(--code-fg)' },
	{ tag: t.invalid, color: 'var(--warn-bd)' },
]));

// The keys of the editor: Ctrl+Enter runs, Tab accepts the selected completion (as Enter does) and
// otherwise indents.
export const keys = (onRun) => [
	{ key: cmKey('run'), run: () => (onRun(), true) },
	{ key: cmKey('accept'), run: CM.acceptCompletion },
	CM.indentWithTab,
];

// The editor in `parent`; onChange(text) after every edit, onRun() on Ctrl+Enter.
export function createEditor(parent, { onChange, onRun }) {
	const states = new Map();
	const extensions = (lang) => [
		CM.basicSetup,
		CM.keymap.of(keys(onRun)),
		theme,
		highlight,
		CM.EditorView.updateListener.of((u) => u.docChanged && onChange(u.state.doc.toString())),
		...(LANGS[lang] ?? (() => []))(),
	];
	const view = new CM.EditorView({ parent, state: CM.EditorState.create({ doc: '', extensions: extensions('scheme') }) });
	let key = null;
	return {
		// Shows a node: its kept state, or a new one from its source.
		show(node) {
			if (key !== null) states.set(key, view.state);
			key = node ? node.id : null;
			const kept = node && states.get(node.id);
			view.setState(kept && kept.doc.toString() === node.source
				? kept : CM.EditorState.create({ doc: node?.source ?? '', extensions: extensions(node?.lang) }));
			view.contentDOM.setAttribute('aria-label', node ? `Code of ${node.name}` : 'No node');
		},
		// The node was renamed.
		rename(node) { view.contentDOM.setAttribute('aria-label', `Code of ${node.name}`); },
		// Marks a line as the error, or clears the marks (line null).
		mark(line, text) {
			const doc = view.state.doc;
			if (!line || line > doc.lines) return view.dispatch(CM.setDiagnostics(view.state, []));
			const l = doc.line(line);
			view.dispatch(CM.setDiagnostics(view.state, [{ from: l.from, to: l.to, severity: 'error', message: text }]));
			view.dispatch({ selection: { anchor: l.from }, scrollIntoView: true });
			view.focus();
		},
		forget(node) { states.delete(node.id); },
	};
}
