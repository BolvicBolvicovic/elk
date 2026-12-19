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

// ---- files ---------------------------------------------------------------------------------
// A node as a file of its language, with a header comment on running it outside the page, and the
// way back. All the nodes together are one .json (the packed list).

export const EXT = { scheme: '.scm', c: '.c', python: '.py' };
const COMMENT = { scheme: ';', c: '//', python: '#' };
const HEADER = 'Exported from the elk playground.';

// The header lines of a node's file, as comments of its language.
export function hint(node) {
	// setup() and loop() are both optional in a node; a mention in a comment is not a definition.
	const defines = (name) => node.lang === 'python'
		? new RegExp(`^def\\s+${name}\\s*\\(`, 'm').test(node.source)
		: new RegExp(`\\b${name}\\s*\\([^)]*\\)\\s*\\{`).test(node.source.replace(/\/\*[^]*?\*\/|\/\/.*/g, ''));
	const withSetup = defines('setup');
	const withLoop = defines('loop');
	const lines = {
		scheme: [
			HEADER,
			'Run it with the elk binary: elk --config FILE (add --web to watch it in a browser).',
		],
		c: [
			HEADER,
			'A node: setup() says what to add and loop() runs every second. To run it outside the page, add a',
			'main() and link libelk (docs/user/library/library-start.md):',
			...(withSetup ? [
				'  int main(void) {',
				'      elk_t* ctx = NULL;',
				'      if (elk_build(setup(), &ctx) != ELK_OK) return 1;',
				`      while (elk_step(ctx, 1000) == ELK_OK)${withLoop ? ' loop(ctx);' : ' {}'}`,
				'      elk_destroy(ctx);',
				'      return 0;',
				'  }',
			] : [
				'  #include <unistd.h>',
				'  int main(void) {   /* a client node has no setup() and ignores ctx */',
				`      for (;;) { ${withLoop ? 'loop(NULL); ' : ''}sleep(1); }`,
				'  }',
			]),
			'  cc -Iinclude FILE lib/libelk.a -lm -lssl -lcrypto -o node   (no -lssl -lcrypto if libelk was built with WITH_TLS=0)',
		],
		python: [
			HEADER,
			'A node: setup() says what to add and loop(ctx) runs every second. To run it outside the page,',
			'point ELK_LIB at libelk.so and add (docs/user/python/python-start.md):',
			'  import asyncio',
			'  async def main():',
			...(withSetup ? [
				'      ctx = elk.Context.build(setup())',
				'      serving = asyncio.create_task(ctx.serve_all())',
			] : [
				'      ctx = None   # a client node has no setup() and ignores ctx',
			]),
			'      while True:',
			withLoop ? '          loop(ctx)' : '          pass   # this node has no loop()',
			'          await asyncio.sleep(1)',
			'  asyncio.run(main())',
			'  ELK_LIB=/path/to/libelk.so PYTHONPATH=python python3 FILE',
		],
	}[node.lang];
	return lines.map((l) => `${COMMENT[node.lang]} ${l}`.trimEnd()).join('\n') + '\n\n';
}

// The file name of a node: its name with only letters, digits, dot, dash and underscore.
export function fileName(node) {
	const base = node.name.replace(/[^A-Za-z0-9._-]+/g, '_').replace(/^[._-]+/, '') || 'node';
	return base + EXT[node.lang];
}

// What a download of one node holds.
export function exportNode(node) {
	return { file: fileName(node), text: hint(node) + node.source };
}

// What a download of every node holds.
export function exportAll(nodes) {
	return { file: 'elk-playground.json', text: pack(nodes) };
}

// A name for a second node called `name`: "pump" gives "pump (2)", "pump (2)" gives "pump (3)", the
// first number not taken. The base is cut so the result fits NAME_MAX.
export function copyName(nodes, name) {
	const base = name.replace(/ \(\d+\)$/, '');
	for (let n = 2; ; n++) {
		const suffix = ` (${n})`;
		const candidate = base.slice(0, NAME_MAX - suffix.length) + suffix;
		if (!nodes.some((m) => m.name === candidate)) return candidate;
	}
}

function freeName(nodes, name) {
	return nodes.some((n) => n.name === name) ? copyName(nodes, name) : name;
}

// The nodes (without ids) that file `file` with text `text` adds to `nodes`, or { why } when it is
// not one this page can read: the language comes from the extension, the name from the file name,
// and a header written by exportNode() is dropped.
export function importFile(nodes, file, text) {
	const dot = file.lastIndexOf('.');
	const ext = dot < 0 ? '' : file.slice(dot).toLowerCase();
	const lang = Object.keys(EXT).find((l) => EXT[l] === ext);
	let added;
	if (ext === '.json') {
		added = unpack(text);
		if (!added) return { why: `${file} is not a playground exported by this page` };
	} else if (lang) {
		const first = `${COMMENT[lang]} ${HEADER}`;
		const body = text.startsWith(first) && text.includes('\n\n') ? text.slice(text.indexOf('\n\n') + 2) : text;
		if (body.length > LIMITS.source) return { why: `${file} is too large` };
		const name = file.slice(0, dot).trim().slice(0, NAME_MAX) || 'node';
		added = [{ lang, name, source: body }];
	} else {
		return { why: `${file}: only ${Object.values(EXT).join(', ')} and .json files can be imported` };
	}
	if (nodes.length + added.length > LIMITS.nodes) return { why: `At most ${LIMITS.nodes} nodes` };
	const all = [...nodes];
	const out = added.map((n) => {
		const copy = { ...n, name: freeName(all, n.name) };
		all.push(copy);
		return copy;
	});
	return { nodes: out };
}
