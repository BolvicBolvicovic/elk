// The keyboard shortcuts of the playground, in one table: the overlay lists it, and the keymaps
// (js/editor.js, js/main.js) read their keys from it, so the list cannot drift from the bindings.
// `cm` is the CodeMirror key name of a shortcut of the editor (tests/wasm/editor.mjs checks that
// the editor binds each one); `event` is what a shortcut of the page matches in a keydown event.

export const SHORTCUTS = [
	{ id: 'run', keys: 'Ctrl+Enter', does: 'Run the nodes, or restart them', cm: 'Mod-Enter', event: { key: 'Enter', mod: true } },
	{ id: 'complete', keys: 'Ctrl+Space', does: 'Open the suggestions anywhere in the editor', cm: 'Ctrl-Space' },
	{ id: 'accept', keys: 'Tab or Enter', does: 'Accept the selected suggestion (Tab indents when none is open)', cm: 'Tab' },
	{ id: 'close', keys: 'Esc', does: 'Close the suggestions, or cancel a rename', cm: 'Escape' },
	{ id: 'docs', keys: 'F1 or Ctrl+click', does: 'Open the reference page of the Scheme key under the cursor', cm: 'F1' },
	{ id: 'rename', keys: 'F2 or double-click', does: 'Rename the focused node tab (Enter keeps the name)', event: { key: 'F2' } },
	{ id: 'move-left', keys: 'Alt+Left', does: 'Move the focused node tab left (the order is the build order)', event: { key: 'ArrowLeft', alt: true } },
	{ id: 'move-right', keys: 'Alt+Right', does: 'Move the focused node tab right', event: { key: 'ArrowRight', alt: true } },
	{ id: 'help', keys: '?', does: 'Show this list (outside the editor and the fields)', event: { key: '?' } },
];

// The CodeMirror key name of the shortcut `id`.
export function cmKey(id) {
	return SHORTCUTS.find((s) => s.id === id).cm;
}

// Whether the keydown event `e` is the shortcut `id` of the page. Ctrl and Cmd are the same
// modifier; Shift is ignored (it is part of the character of `?`).
export function matches(e, id) {
	const { event } = SHORTCUTS.find((s) => s.id === id);
	return e.key === event.key
		&& Boolean(e.altKey) === Boolean(event.alt)
		&& Boolean(e.ctrlKey || e.metaKey) === Boolean(event.mod);
}
