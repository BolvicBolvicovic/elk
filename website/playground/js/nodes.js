// The node list of the playground, as pure functions (no DOM), so Node can test them
// (tests/wasm/nodes.mjs). A node is { id, lang, name, source }; the order of the list is the order
// the page builds them in.

export const NAME_MAX = 40;

// The name `text` would give node `id`: trimmed, not empty, at most NAME_MAX characters and not
// the name of another node. Returns the name, or null with the reason in `why`.
export function checkName(nodes, id, text) {
	const name = text.trim();
	if (!name) return { name: null, why: 'A name cannot be empty' };
	if (name.length > NAME_MAX) return { name: null, why: `A name has at most ${NAME_MAX} characters` };
	if (nodes.some((n) => n.id !== id && n.name === name)) return { name: null, why: `Another node is called ${name}` };
	return { name, why: '' };
}

// Renames node `id`; returns the check, whose `name` is null when nothing changed.
export function rename(nodes, id, text) {
	const check = checkName(nodes, id, text);
	const node = nodes.find((n) => n.id === id);
	if (check.name !== null && node) node.name = check.name;
	return check;
}

// Moves the node at index `from` to index `to` (the list keeps its other nodes in order). Returns
// false when either index is outside the list or they are equal.
export function move(nodes, from, to) {
	if (from === to || from < 0 || to < 0 || from >= nodes.length || to >= nodes.length) return false;
	nodes.splice(to, 0, ...nodes.splice(from, 1));
	return true;
}

// ---- saving and sharing --------------------------------------------------------------------
// The list as text: versioned JSON of { lang, name, source } (ids are the page's), for the browser's
// storage as it is and for a link deflated and written in base64url. Input is untrusted (a link
// comes from anyone), so reading checks everything and bounds what it inflates.

export const LANGS = ['scheme', 'c', 'python'];
export const LIMITS = { nodes: 32, source: 256 * 1024, inflated: 1024 * 1024 };
const VERSION = 1;

export function pack(nodes) {
	return JSON.stringify({ v: VERSION, nodes: nodes.map(({ lang, name, source }) => ({ lang, name, source })) });
}

// The nodes of packed text (without ids), or null when it is not a list this page wrote.
export function unpack(text) {
	let data;
	try { data = JSON.parse(text); } catch { return null; }
	if (data?.v !== VERSION || !Array.isArray(data.nodes)) return null;
	if (data.nodes.length < 1 || data.nodes.length > LIMITS.nodes) return null;
	const out = [];
	let size = 0;
	for (const n of data.nodes) {
		if (typeof n?.source !== 'string' || typeof n.name !== 'string' || !LANGS.includes(n.lang)) return null;
		if (checkName(out, -1, n.name).name !== n.name) return null;
		size += n.source.length;
		if (size > LIMITS.source) return null;
		out.push({ lang: n.lang, name: n.name, source: n.source });
	}
	return out;
}

async function drain(stream) {
	const reader = stream.getReader();
	const parts = [];
	let size = 0;
	for (;;) {
		const { done, value } = await reader.read();
		if (done) break;
		size += value.length;
		if (size > LIMITS.inflated) { await reader.cancel(); throw new Error('too large'); }
		parts.push(value);
	}
	const bytes = new Uint8Array(size);
	let at = 0;
	for (const p of parts) { bytes.set(p, at); at += p.length; }
	return bytes;
}

// The link text of the nodes: deflate-raw, then base64url.
export async function encode(nodes) {
	const raw = new Blob([pack(nodes)]).stream().pipeThrough(new CompressionStream('deflate-raw'));
	let bin = '';
	for (const b of await drain(raw)) bin += String.fromCharCode(b);
	return btoa(bin).replaceAll('+', '-').replaceAll('/', '_').replace(/=+$/, '');
}

// The nodes of a link text, or null when it is damaged, too large or not a list.
export async function decode(text) {
	try {
		const bin = atob(text.replaceAll('-', '+').replaceAll('_', '/'));
		const bytes = Uint8Array.from(bin, (c) => c.charCodeAt(0));
		const raw = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
		return unpack(new TextDecoder('utf-8', { fatal: true }).decode(await drain(raw)));
	} catch {
		return null;
	}
}

// Whether the list has no room for another node: a saved list over LIMITS.nodes could not be read
// back, so the page stops adding at the limit.
export function full(nodes) {
	return nodes.length >= LIMITS.nodes;
}
