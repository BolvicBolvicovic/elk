// Loads the browser modules of src/webui/js/ into a vm context with a minimal DOM stub, so a test
// can call them from Node. The modules are plain scripts that declare one top-level `const` each
// (`const codec = ...`); like in the page they share one global scope, so they are loaded in the
// order the caller names them and read back by name.

import vm from 'node:vm';
import fs from 'node:fs';

const JS = new URL('../../src/webui/js/', import.meta.url);

// An element with the parts of the DOM the modules use: children, text, attributes, class names and
// the listeners they add (kept in `listeners`, so a test can fire them).
export class Element {
	constructor(tag, doc) {
		this.tagName = tag;
		this.ownerDocument = doc;
		this.children = [];
		this.parentNode = null;
		this.attributes = {};
		this.listeners = {};
		this.style = {};
		this._value = '';
		this.className = '';
		this.textContent = '';
		this.dataset = {};
		this.hidden = false;
		this.disabled = false;
		const names = new Set();
		this.classList = { add: (n) => names.add(n), remove: (n) => names.delete(n), contains: (n) => names.has(n), toggle: (n, on) => ((on ?? !names.has(n)) ? names.add(n) : names.delete(n)) };
	}

	// Like an input's: whatever is assigned reads back as text.
	get value() { return this._value; }
	set value(v) { this._value = String(v); }

	get firstChild() { return this.children[0] ?? null; }

	appendChild(child) {
		child.parentNode = this;
		this.children.push(child);
		return child;
	}

	removeChild(child) {
		this.children.splice(this.children.indexOf(child), 1);
		child.parentNode = null;
		return child;
	}

	setAttribute(name, value) { this.attributes[name] = String(value); }
	getAttribute(name) { return name in this.attributes ? this.attributes[name] : null; }

	addEventListener(type, fn) { (this.listeners[type] ??= []).push(fn); }

	// Calls the listeners of `type`, as the browser would on an event.
	fire(type, event = {}) { for (const fn of this.listeners[type] ?? []) fn({ target: this, preventDefault() {}, ...event }); }

	focus() { this.ownerDocument.activeElement = this; }
	querySelector() { return null; }
	querySelectorAll() { return []; }
}

// A document whose elements by id are the ones a test registers with element().
export function makeDocument() {
	const ids = new Map();
	const doc = {
		ids,
		createElement: (tag) => new Element(tag, doc),
		createTextNode: (text) => Object.assign(new Element('#text', doc), { textContent: String(text) }),
		createElementNS: (ns, tag) => new Element(tag, doc),
		getElementById: (id) => ids.get(id) ?? null,
		documentElement: null,
	};
	doc.documentElement = new Element('html', doc);
	doc.element = (id, tag = 'div') => {
		const e = new Element(tag, doc);
		ids.set(id, e);
		return e;
	};
	return doc;
}

// Loads src/webui/js/<name>.js for every name, in order, and returns { document, ...modules }.
// `globals` is added to the context: a test passes its own `fetch` there.
export function load(names, globals = {}) {
	const document = makeDocument();
	const context = vm.createContext({ document, console, setTimeout, clearTimeout, ...globals });
	for (const name of names) {
		const file = new URL(`${name}.js`, JS);
		vm.runInContext(fs.readFileSync(file, 'utf8'), context, { filename: file.pathname });
	}
	// One declaration per module, named like its file in camelCase (plot_add.js is plotAdd).
	const modules = Object.fromEntries(names.map((name) => {
		const id = name.replace(/_(\w)/g, (_, c) => c.toUpperCase());
		return [id, vm.runInContext(id, context)];
	}));
	return { document, ...modules };
}
