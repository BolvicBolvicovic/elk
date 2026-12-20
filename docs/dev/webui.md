# Web UI sources

The [web UI](../user/observability/web-ui.md) is served as one self-contained page, but its sources
are split: the markup, the stylesheet and one file per JavaScript module. The build merges and
minifies them into that page and embeds it in the library.

## Layout

| File | Content |
|---|---|
| [`src/webui/index.html`](https://github.com/BolvicBolvicovic/elk/blob/main/src/webui/index.html) | the markup, with directives that pull in the rest |
| [`src/webui/style.css`](https://github.com/BolvicBolvicovic/elk/blob/main/src/webui/style.css) | the stylesheet (dark theme on `:root`, light theme on `[data-theme="light"]`) |
| [`src/webui/graph.css`](https://github.com/BolvicBolvicovic/elk/blob/main/src/webui/graph.css) | the stylesheet of `graph.js`, coloured by `--g-*` variables the page sets |
| [`src/webui/logo.html`](https://github.com/BolvicBolvicovic/elk/blob/main/src/webui/logo.html) | the two logo SVGs of the header (the favicon is a copy of the first) |
| [`src/webui/js/`](https://github.com/BolvicBolvicovic/elk/blob/main/src/webui/js) | the JavaScript modules, below |
| [`src/webui/webui.c`](https://github.com/BolvicBolvicovic/elk/blob/main/src/webui/webui.c) | serves the page on `/` and `/index.html` from the generated `page_data.h` |

`page_data.h` is generated and gitignored. Edit the sources and rebuild; the Makefile rule depends on
every `src/webui/*.html`, `*.css` and `js/*.js`, so a new file is picked up without a Makefile change.

## Modules

Each module is one file that declares one name, a function called with the modules it uses and
returning its interface:

```js
const table = (function (dom, api, codec, session) {
  /* private state and functions */
  return { init, load, rows, showValue, showError, syncChecks };
}(dom, api, codec, session));
```

The arguments are the module's whole dependency list; it reaches nothing else, and nothing reaches
its private state. A module that must call one loaded after it (the table asks the poller to
refresh, the plot tells the table its selection changed) takes those calls as hooks in `init()`,
which `main.js` wires. The comment at the top of each file lists its exports and hooks.

| Module | Uses | Role |
|---|---|---|
| `theme_init.js` | | in `<head>`: applies the saved or system theme before the first paint |
| `dom.js` | | `$`, `el`, `svg`, `clear`, `say` (status text), `number` (parse an input) |
| `api.js` | | `call()` (one control API request), `all()` (every page of a paged list) |
| `codec.js` | | the table names, `isBit()`, `decode()` (registers to text by type, byte and word order) |
| `session.js` | | the only shared state: page, device, table, view, pause and the reply generation `gen` |
| `theme.js` | dom | favicon and theme button |
| `table.js` | dom, api, codec, session | the points table and its pages |
| `plot.js` | dom, codec, session | the series, the chart (one lane per series, each with its own y scale; the pure `lanes()` and `yrange()` lay them out) and its zoom, pan, scrollbar, measure and legend |
| `plot_add.js` | dom, api, codec, session, plot | the Add point combobox |
| `faults.js` | dom, api, session | the faults card and tile |
| `actions.js` | dom, api, session | the actions card |
| `writer.js` | dom, api, session | the write form |
| `slider.js` | dom, api, session | the slider and the slide presets of the Write card (page-side writers of a point's value, rate-limited) |
| `manage.js` | dom, api, session | the add and remove forms: devices on the overview, points, functions and endpoint assignment on a device page |
| `graph.js` | dom | the graph of what runs (columns of cards, the lines between them, per-card logs, clickable cards), shared with the playground |
| `endpoint_faults.js` | dom | the endpoint fault chips and form of a server card, shared with the playground |
| `overview.js` | dom, api, session, graph, endpoint_faults | the overview page: draws the graph from the devices, remotes, endpoint states, endpoint faults and metrics |
| `poll.js` | dom, api, codec, session, table, plot, faults | the timer, the batched reads, the rate |
| `main.js` | all | wiring, the pages (overview, or a device on `#device/UNIT`), header controls, tabs, device tiles, start-up |

`index.html` lists the modules in this order. The rules of the page hold in every module: text
reaches the DOM only through `textContent` (never `innerHTML`), no external resources, no framework,
and `tests/obs.c` checks that the main element ids are in the served page.

## The graph and endpoint fault controls, shared with the playground

`graph.js`, `graph.css` and `endpoint_faults.js` are the only copies of the graph of what runs and
of the endpoint fault controls: the web UI draws its overview with them, and the
[playground](../user/playground.md) draws its servers, devices, client nodes and their logs with
them and puts the same endpoint fault form on its server cards. `make playground` (or
`make playground-webui` alone, after an edit) copies `dom.js`, `codec.js`, `session.js`, `table.js`,
`plot.js`, `plot_add.js`, `poll.js`, `writer.js`, `slider.js`, `faults.js`, `actions.js`, `graph.js`, `endpoint_faults.js`, `graph.css` and the page's own `api_worker.js` (below) to
`website/playground/webui/` (gitignored), where the page loads them as plain scripts
and maps the `--g-*` colours to the site's theme. So both use nothing but `dom`, take everything
they draw as data (`graph.create(host, empty).render(columns)` and
`endpointFaults.controls(faults, onSet, onClear)`, see the comments at their tops) and keep no state
of the web UI.

## The control API transport of the playground

A module reaches the control API only through `api` (`call(method, path, body)` resolves with the
parsed JSON or rejects with the server's error message; `all(path, key)` follows `next`). That pair
is the transport contract: `api.js` implements it over `fetch`, and
[`website/playground/js/api_worker.js`](https://github.com/BolvicBolvicovic/elk/blob/main/website/playground/js/api_worker.js)
implements it for the playground, where there is no server to fetch from: a call posts
`{ type: 'http', id, method, path, body }` to the runtime worker, which runs it against the control
API of the context it belongs to on the page's virtual network (`Elk.apiCall`, see
[the WebAssembly build](wasm.md)) and answers `{ type: 'http-reply', id, status, body }` (or `error`).
`main.js` of the playground hands each new worker to `api.attach()` and every `http-reply` message to
`api.reply()`; a call still waiting when the worker is replaced rejects. The playground's `api` is
global like the web UI's, so a shared module loads unchanged. Device routes go to the context that
holds the unit id; `/api/devices`, `/api/endpoints` and `/api/remotes` are the lists of all the
nodes' contexts joined (the playground's own control endpoints left out). A change to the contract
(a new function of `api`) goes into both files.

## The device view in the playground

The playground's device panel is the points table, plot, Write, Actions and Faults cards of the device page.
`table.js`, `plot.js`, `plot_add.js`, `poll.js`, `writer.js`, `slider.js`, `faults.js` and `actions.js` find their elements by id, so
[`website/playground/index.html`](https://github.com/BolvicBolvicovic/elk/blob/main/website/playground/index.html)
repeats that markup (`tests/wasm/device_page.mjs` checks that every id those modules use is there),
and [`website/playground/js/device_view.js`](https://github.com/BolvicBolvicovic/elk/blob/main/website/playground/js/device_view.js)
does what `main.js` does for a device: it wires the modules' hooks, the table and view tabs, and
starts the poller and resets the plot when a device opens. The page's Pause sets `session.paused`, which
`poll.js` and `plot.js` read. `poll.js` also asks the faults card to reload (`faults.loadIfStale()`). The
endpoint fault chips of the server cards are not part of the panel: they stay on `endpoint_faults.js`. The rules of the view are in `device.css`, split out of `style.css` (which keeps the page: the
theme variables, the header, the device tiles and the status); both are inlined by the web UI.
`make playground-webui` copies `device.css` inside `.pg-device { ... }` (CSS nesting), so its rules
reach the panel only, and `playground.css` sets the colours the rules read (`--panel`, `--line2`,
`--acc`, ...) from the site's theme on `.pg-device`, as `style.css` sets them on `:root`. So a rule in
`device.css` must not use `:root`, `html`, `body` or `*`, and it uses colours only through those
variables.

## Tests

`make tests WHAT=webui` (also part of `WHAT=all` and chosen by `auto` when `src/webui/` or `tests/webui/`
changes; skipped with a message when `node` is missing) runs
[`tests/webui/webui.mjs`](https://github.com/BolvicBolvicovic/elk/blob/main/tests/webui/webui.mjs).
[`tests/webui/harness.mjs`](https://github.com/BolvicBolvicovic/elk/blob/main/tests/webui/harness.mjs)
loads the files of `src/webui/js/` into a `vm` context, in the order a test names them, as the page's
bundle does, and returns the module each declares (`load(['dom', 'api'], { fetch })` gives `{ dom, api,
document }`). The context has a small DOM stub (elements with children, text, attributes and
recorded listeners; `document.element(id)` registers an element for `dom.$`) and whatever globals
the test passes, such as a canned `fetch`. A new module needs no change there; a test of one that
touches more of the DOM adds what it uses to the stub. Arrays and objects a module returns come
from the context's own prototypes: compare them through `JSON.parse(JSON.stringify(x))`.

## Build

[`tools/webui_bundle.sh`](https://github.com/BolvicBolvicovic/elk/blob/main/tools/webui_bundle.sh)
(POSIX `sh` and `awk`, so it runs on every build host: Linux, the MinGW cross build, MSYS2,
Emscripten) reads `index.html` and writes the page; the Makefile turns it into the byte array with
`od` and `awk`. Directives, each alone on its line:

| Directive | Becomes |
|---|---|
| `<link rel="stylesheet" href="F">` | `<style>` with F inlined |
| `<script src="F"></script>` | consecutive ones: one `<script>` with the files in order inside one `"use strict"` function, so module names stay out of the global scope |
| `<!--#include file="F" -->` | the markup of F |

Minifying is line-based and conservative: indentation, trailing blanks, empty lines and comments
that start a line go; line breaks stay, so automatic semicolons and HTML whitespace keep their
meaning, and a comment after code stays. The script refuses what this could break, naming the file
and line: a template literal over several lines (an odd number of backticks on a line), a line
ending in a backslash, a `/*` comment after code that does not end on its line, `</script` in a
script or `</style` in a stylesheet, an HTML comment over several lines, and inline `<script>`,
`<style>`, `<pre>` or `<textarea>` in the markup. The output depends only on the source bytes, so
builds stay reproducible.

To look at the page as served: `sh tools/webui_bundle.sh src/webui/index.html > /tmp/page.html`.
