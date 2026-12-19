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
