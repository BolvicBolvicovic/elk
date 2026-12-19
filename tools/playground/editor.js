// Entry of the CodeMirror bundle the playground loads (website/playground/codemirror.js, built by
// `make playground` with the versions of package.json): only what js/editor.js uses.
export { EditorView, keymap, showTooltip } from '@codemirror/view';
export { EditorState, StateField } from '@codemirror/state';
export { basicSetup } from 'codemirror';
export { indentWithTab } from '@codemirror/commands';
export { StreamLanguage, HighlightStyle, syntaxHighlighting, syntaxTree, ensureSyntaxTree } from '@codemirror/language';
export { tags } from '@lezer/highlight';
export { autocompletion, snippetCompletion, acceptCompletion, CompletionContext } from '@codemirror/autocomplete';
export { setDiagnostics } from '@codemirror/lint';
export { cpp } from '@codemirror/lang-cpp';
export { python } from '@codemirror/lang-python';
export { scheme } from '@codemirror/legacy-modes/mode/scheme';
