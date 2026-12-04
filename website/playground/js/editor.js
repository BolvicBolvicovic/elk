// The code editor: CodeMirror (../codemirror.js, bundled by `make playground`) with completions
// from ../completions.json, generated from mogbus.h, the Python package and the config reference.
// One editor state per node, so each keeps its own undo history.

import * as CM from '../codemirror.js';
import { fetchBytes } from './mogbus.js';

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

// Scheme: the keys valid inside the form around the cursor ("(ramp" inside "(holding ...)").
function schemeSource(ctx) {
	const word = ctx.matchBefore(/\([a-z0-9-]*/);
	if (!word || (word.from === word.to && !ctx.explicit)) return null;
	const forms = [];
	const text = ctx.state.doc.sliceString(0, word.from);
	for (let i = 0; i < text.length; i++) {
		switch (text[i]) {
		case ';': {
			const end = text.indexOf('\n', i);
			i = end < 0 ? text.length : end;
		} break;
		case '"': {
			while (++i < text.length && text[i] !== '"') {
				if (text[i] === '\\') i++;
			}
		} break;
		case '(': forms.push(/^\(([a-z0-9-]*)/.exec(text.slice(i, i + 64))[1]); break;
		case ')': forms.pop(); break;
		}
	}
	const parent = forms.at(-1) ?? '';
	const seen = new Set();
	const options = data.scheme.filter((k) => k.parents.includes(parent) && !seen.has(k.label) && seen.add(k.label))
		.map((k) => option(k, { type: 'property', detail: parent ? `in (${parent} ...)` : 'top level' }));
	return { from: word.from + 1, options, validFor: /^[a-z0-9 -]*$/ };
}

// C: functions (inserted with their parameters as placeholders), types, constants; struct fields
// after `.` or `->`.
function cSource(ctx) {
	const word = ctx.matchBefore(/[A-Za-z_]\w*/);
	const member = ctx.matchBefore(/(\.|->)\w*/);
	if (member) {
		return { from: member.to - (member.text.match(/\w*$/)[0].length),
			options: data.c.filter((i) => i.type === 'property').map((i) => option(i)), validFor: /^\w*$/ };
	}
	if (!word && !ctx.explicit) return null;
	const options = data.c.filter((i) => i.type !== 'property').map((i) => {
		if (i.type !== 'function') return option(i);
		const params = i.params === 'void' ? [] : i.params.split(',').map((p) => p.trim().match(/(\w+)(\[\])?$/)?.[1] ?? 'arg');
		return CM.snippetCompletion(`${i.label}(${params.map((p) => `\${${p}}`).join(', ')})`, option(i));
	});
	return { from: word ? word.from : ctx.pos, options, validFor: /^\w*$/ };
}

// Python: after `mogbus.` the package's names; after `x.` the members of x's class, guessed from
// `x = ...` assignments (`dev = ctx.add_device(...)` gives a Device) and usual names.
const GUESS = { ctx: 'Context', context: 'Context', dev: 'Device', device: 'Device', client: 'Client', server: 'Server',
	srv: 'Server', access: 'Access' };

function pythonClass(doc, name, depth = 0) {
	if (depth > 4) return null;
	let cls = null;
	for (const m of doc.matchAll(new RegExp(`\\b${name}\\s*=\\s*(?:mogbus\\.)?(\\w+)(?:\\.(\\w+))?\\(`, 'g'))) {
		if (!m[2]) cls = data.python.some((i) => i.type === 'class' && i.label === m[1]) ? m[1] : cls;
		else {
			const owner = pythonClass(doc, m[1], depth + 1) ?? GUESS[m[1]];
			cls = data.python.find((i) => i.label === m[2] && (!owner || i.cls === owner))?.returns ?? cls;
		}
	}
	return cls ?? GUESS[name] ?? null;
}

function pythonSource(ctx) {
	const member = ctx.matchBefore(/(\w+)\.\w*/);
	if (member) {
		const [owner] = member.text.split('.');
		const from = member.from + owner.length + 1;
		if (owner === 'mogbus') return { from, options: data.python.filter((i) => i.module).map((i) => option(i)), validFor: /^\w*$/ };
		const cls = pythonClass(ctx.state.doc.toString(), owner);
		const known = data.python.filter((i) => i.cls && (!cls || i.cls === cls));
		const seen = new Set();
		return { from, options: known.filter((i) => !seen.has(i.label) && seen.add(i.label)).map((i) => option(i)), validFor: /^\w*$/ };
	}
	const word = ctx.matchBefore(/\w+/);
	if (!word && !ctx.explicit) return null;
	return { from: word ? word.from : ctx.pos, options: data.python.filter((i) => i.module).map((i) => option(i)), validFor: /^\w*$/ };
}

// The completion source of each language (exported for tests/wasm/editor.mjs).
export const sources = { scheme: schemeSource, c: cSource, python: pythonSource };

const LANGS = {
	scheme: () => [CM.StreamLanguage.define(CM.scheme), CM.autocompletion({ override: [schemeSource] })],
	c: () => [CM.cpp(), CM.autocompletion({ override: [cSource] })],
	python: () => [CM.python(), CM.autocompletion({ override: [pythonSource] })],
};

const theme = CM.EditorView.theme({
	'&': { height: '100%', background: 'var(--code-bg)', color: 'var(--code-fg)', fontSize: '.9rem' },
	'.cm-scroller': { fontFamily: 'var(--mono)', lineHeight: '1.5' },
	'.cm-gutters': { background: 'var(--code-bg)', color: 'var(--fg-faint)', border: 'none' },
	'.cm-activeLine, .cm-activeLineGutter': { background: 'var(--bg-hover)' },
	'&.cm-focused .cm-cursor': { borderLeftColor: 'var(--fg)' },
});

// The editor in `parent`; onChange(text) after every edit, onRun() on Ctrl+Enter.
export function createEditor(parent, { onChange, onRun }) {
	const states = new Map();
	const extensions = (lang) => [
		CM.basicSetup,
		CM.keymap.of([{ key: 'Mod-Enter', run: () => (onRun(), true) }, CM.indentWithTab]),
		theme,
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
