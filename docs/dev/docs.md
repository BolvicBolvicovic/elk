# Documentation site

The site in `website/docs/` is generated from Doxygen's XML by `tools/docs/build.py` (Python 3
standard library only, deterministic output). Doxygen reads the Markdown pages and the C headers;
the generator renders them as one site with its own theme.

```bash
make docs                                  # Doxygen (warnings are errors), brief check, site
make site                                  # docs plus the playground (needs Emscripten)
python3 -m http.server -d website/docs     # preview at http://localhost:8000
```

Other targets: `make clean` removes `website/docs` with the other build outputs (`make distclean` is the
same), `make re` is `clean` then `all`, and `make commands` rebuilds under `bear` to write
`compile_commands.json`.

`website/docs/` holds the site (`index.html`, `user/`, `dev/`, `api/`, `assets/`), `website/docs/xml/`
(the generator's input) and `website/docs/internals/`, Doxygen's own HTML with the source and struct
browser for contributors. Pages that are not in the manifest, a link that does not resolve, an
unknown reference section or a reference entry out of order fail the build.

## The manifest

`docs/site.json` is the only place that decides what is on the site and in which order:

```json
{
  "home": "README.md",
  "home_nav": "Overview",
  "sections": [
    {"title": "Guide", "items": ["docs/user/get-started.md"]},
    {"title": "Reference", "items": [
      "docs/user/config/format.md",
      {"index": "docs/user/config/endpoint/index.md", "title": "Endpoint",
       "groups": [{"title": "Endpoint", "entries": ["docs/user/config/endpoint/link.md"]}]},
      {"api": "include/elk.h", "title": "C API"}
    ]},
    {"title": "Contributing", "items": ["CONTRIBUTING.md"]}
  ]
}
```

- A section may carry `"part"`: consecutive sections with the same part form one collapsible group in the
  navigation (a part with a single section lists its pages directly). The parts follow Diátaxis: Get started,
  Tutorial, How-to guides, Reference, Explanation and Contributing; put a new page in the part that matches
  what the reader is doing, not in the part of its topic.
- A string is a guide page (path relative to the repository root); `{"page": path, "title": ...}`
  overrides the title.
- `{"index": path, "entries": [...]}` (or `"groups": [{"title", "entries"}]`) declares a reference
  index and its entry pages. The entries become children of the index in the navigation.
- `{"link": "internals/index.html", "title": "Source browser"}` adds a button to a page outside the
  manifest (the path is relative to the docs root; the source browser is skipped with `--no-internals`).
- `{"api": "include/elk.h"}` generates the C API pages and `{"pyapi": "python/elk/core.py",
  "groups": [{"title", "items": [names]}]}` the Python API pages (see below).
- Every page Doxygen sees (`INPUT` in the `Doxyfile`) must be listed, otherwise the build fails
  naming the file. A new page therefore needs a manifest line.
- URLs follow the path: `docs/user/x.md` becomes `user/x.html`, `README.md` is `index.html`, other
  root files are lowercase (`contributing.html`). `base` (default `docs`) is the prefix stripped.

## Page conventions

Write plain Markdown: one `#` title, `##` and `###` sections, short pages. Rules the generator
relies on:

- Links between pages are relative `.md` links, optionally with `#heading`. Anchors are the
  GitHub-style slug of the heading; duplicates on a page get `-2`, `-3`. Links to files that are
  not pages use absolute GitHub URLs.
- Code fences carry a language (`scheme`, `bash`, `c`, `python`, `json`, `yaml`, `ini`,
  `powershell`, `text`). Only alternatives are grouped: code blocks that follow each other
  directly in different languages (`bash`, `python`, `scheme`, ...) become one tab group (Stripe-style
  language switcher, the choice is remembered). `json`, `text` and unlabelled blocks are output or
  data and never join a group, so a request followed by its response, or a command followed by its
  output, stays visible. In the examples column a `json`/`text` block directly after a `bash` block
  is labelled Response. Put a paragraph between blocks that are not alternatives.
- Callouts are blockquotes that start with a bold keyword, which also reads well on GitHub:
  `> **Note:** ...`, `> **Warning:** ...`, `> **Tip:** ...`. In header comments `@note` and
  `@warning` give the same result. `> **Summary:** ...` is the purple summary box of a tutorial
  step: put it right under the page title, as the page's first paragraph; it is also the page
  summary used by the search index and meta description.
- Titles may use backticks, as in a heading that names a config form.

## Voice

The guide pages (Get started, Tutorial, How-to guides, Explanation) are written in the voice of
[The Rust Programming Language](https://doc.rust-lang.org/book/): a friendly guide who builds
something with the reader. Reference entries stay terse and exact; the rules below are for everything
else. They are checked by a human reviewer, not by a script.

- **Open with the goal.** The first paragraph says what the reader will have at the end of the page and
  why they would want it ("In this guide we build the image, run it and then change what it runs").
  A page does not open with a feature list or a table.
- **Walk with the reader.** Use "we" for what you do together ("Let's start the server") and "you" for
  choices that are theirs ("If your PLC reads 40001, use address 0"). Use active verbs and the present
  tense. Do not write "the user", "one should" or "it is possible to".
- **Build, then explain.** Show a small complete example first, then explain the two or three lines
  that matter, and only those. Add a feature to the example one step at a time rather than showing the
  final file and explaining all of it.
- **Show the output.** Every command is followed by what it prints, in a `text` block. When a likely
  mistake produces an error, show the error and say what to change, next to the step that causes it.
- **One idea per paragraph.** A paragraph has two to four sentences and teaches one thing. A paragraph
  of more than a hundred words, or one that lists every field of a struct, belongs in the reference
  (the generated C and Python API pages already hold it) or in a table.
- **Name things once.** Introduce a term in italics the first time and link it to the glossary; use
  the same word afterwards (*device*, *point*, *endpoint*, *remote*, never a second name for one of
  them). Give the name of a point for what it is, not for its address, and put the detail in
  `(note ...)`.
- **Stay protocol-neutral unless the page is about a protocol.** A page about devices, points,
  faults, machines, the library or the tools says "a client" and "a request", and uses Modbus and MQTT
  as examples, not as the subject. Pages about one protocol say so in their title and first sentence.
- **Keep asides short.** Use a `> **Note:**`, `> **Tip:**` or `> **Warning:**` callout for one idea that
  interrupts the flow, and no more than two in a page.
- **End with a way forward.** A tutorial step ends with a short recap and the next step. A how-to ends
  with the page that continues it. Do not end on a list of links without a sentence of context.
- **No filler.** Do not write "simply", "just", "easily", "of course" or "obviously": if a step needs
  twenty lines, say so. No marketing and no comparison with other tools on a technical page.

## Reference entries and indexes

A reference **entry** is one config key, behaviour, fault kind, function code, and so on. It is a
page listed under an `index` in the manifest (that is how a page declares itself an entry; there is
no per-page marker). Layout:

```markdown
# `(ramp ...)`

One-sentence summary.

## Syntax

(code block with the syntax line)

## Default

`mode wrap`

## Valid in

- `(holding ...)`

## Behaviour
## Errors
## Examples
## See also
```

- The first paragraph is the summary: shown as the lead and in the index list and search results.
- The `##` sections are optional, but only these names, in this order: `Syntax`, `Default`,
  `Valid in`, `Behaviour`, `Errors`, `Examples`, `See also`.
- `Syntax` (its code block), `Default` and `Valid in` (a bullet list renders as chips) become one
  compact definition block at the top. `Examples` moves into the sticky right column (long lines wrap there); below
  1360 px it appears inline before `See also`. Other sections render in the reading column;
  `###` subsections are allowed inside them.
- An **error index** is a guide page declared as `{"page": "docs/user/config/errors.md", "errors": true,
  "errors_from": ["docs/user/config/format.md"]}`. Its Markdown is a short intro; the generator appends one
  table per reference index under the page's directory (message, link to the entry's Errors section) built
  from the `## Errors` bullets of every entry, plus the guide pages listed in `errors_from`. The message of
  a bullet is its first code span (with any `` `A` / `B` `` alternatives); write
  ``- `message`: what to do``. A bullet that does not start with a code span fails the build.
- An **index** page is a short Markdown page (title and intro). The generator appends a filter box
  and the list of its entries (title and summary, with the manifest's group headings). Typing narrows
  the list as you type.

Start a new entry by copying a real one, for example
[`docs/user/config/endpoint/char-timing.md`](https://github.com/BolvicBolvicovic/elk/blob/main/docs/user/config/endpoint/char-timing.md).

## C API pages

Each public header is rendered like this: `include/elk.h` as `api/index.html` (the file comment and a symbol table) and one page
per group, `include/elk_client.h` under `api-client/` and `include/elk_protocols/modbus.h` under `api-modbus/` (the manifest's
`dir` key). A header without `@name` groups becomes one page named after its title. Groups come from the `@name Section` Doxygen groups of the header (the generator reads the `@name`
lines and assigns each symbol to the last one above it by line number; text in parentheses after the
name is dropped from the title). Each function is a block with a stable
anchor equal to its name: signature in the right column, brief, details, parameter table and return
value from `@param` and `@return`. Macros are one table per group; enums, structs and opaque typedefs
get their own blocks. A new group needs only a new `@name` group comment.

## Python API pages

`python/elk/core.py` is rendered as `pyapi/index.html` (the module docstring, which is a Doxygen
`@file` comment, and a table per group) and one page per `groups` entry of the manifest. Doxygen reads
the docstrings (`PYTHON_DOCSTRING = NO`, so `@brief`, `@param`, `@return`, `@throws` and Markdown
work; `_lib.py` and `__init__.py` are excluded and `_private` names are skipped). Names, signatures,
dataclass fields and enum values come from the source through `ast`, because Doxygen parses type
annotations badly; descriptions come from Doxygen's XML. Rules, each a build error when broken:

- every public class, function and method has a `@brief`; every parameter of the signature has a
  `@param` and nothing else is documented; enum members and class attributes have a `##` comment
  line above them;
- dataclass and `NamedTuple` fields are documented with `@param` in the class docstring (Doxygen
  does not see fields without a default);
- every public name is listed in exactly one manifest group.

A class page block lists its members in a table and each member follows as its own block with the
anchor `Class.member`. Markdown pages link to Python symbols with `\ref elk::core::Device::add_point
"Device.add_point()"` and to the overview with `\ref core.py "Python API"`; relative `.md` links
inside a docstring are relative to the `.py` file.

## Search and theme

The generator writes `assets/search-index.json` (and the same data as `search-index.js`, which the pages
load so the site also works when opened directly from disk): title, section, summary, `##` headings and anchors. The
header search box (`/` focuses it, arrows and Enter navigate) runs entirely in the browser.
The theme is `tools/docs/theme/style.css`, `site.js` and `graph.js` (no frameworks, no CDN, system fonts; light
and dark with a toggle). Syntax highlighting is a small tokenizer in `site.js`.

## Navigation and page graph

Each manifest section is a collapsible group in the left navigation (`<details>`); the group holding
the current page, and the index or API branch under it, start open. `site.js` keeps what the reader
opened or closed in `localStorage` (`elk-nav`) for the other groups.

The right column also shows a graph of the pages. The generator writes `assets/graph-index.js`
(`window.ELK_GRAPH`): every page as a node (URL, title, section, kind, sorted by URL) and every
link in a page body between two pages as an undirected edge (sorted). Navigation, pager and
breadcrumb links do not count, so an index page links its entries but a sibling does not link its
neighbour. `tools/docs/theme/graph.js` lays it out with a small force simulation in SVG (deterministic
start, no dependency) and draws it with the theme's colours: the current page with its linked pages
(`Local`), two hops, or the whole site (`All`; the choice is kept as `elk-graph`); drag to pan or
move a node, wheel to zoom, double click to refit, click a node to open its page, the enlarge button
(or Esc to close) shows it over the page. On guide pages wider than 1360 px it sits under the TOC;
on entry and API pages, whose right column holds the examples, and on narrower screens a round
button at the bottom right opens it as a floating card.

## Comment rules for C

Doc comments use Doxygen: every source file starts with `/** @file @brief ... */`; a type,
function or macro gets `/** @brief One sentence. Details. */` above it; members get `/**< ... */`
after them (or `/** ... */` above); related declarations share a `@name ... @{ ... @}` group.
Public functions in the public headers (`include/elk.h`, `include/elk_client.h`, `include/elk_protocols/*.h`) document every `@param` and `@return`; internal ones add
them only when the brief does not already say it. Comments inside function bodies stay `/* */`.
`make docs` (CI job `docs`) runs Doxygen with warnings as errors, then
`tools/check_docs.sh briefs`, which fails for any file, struct, union, enum or opaque or
function-pointer typedef without a brief, then builds the site (see above).

Typedef layout: forward typedefs (`typedef struct x_t x_t;`, enums and unions alike) are grouped
at the top of the file after the includes; the brief sits directly above the `struct x_t {` or
`enum x_t {` definition (a brief above the typedef would be attached to the typedef, not the
type). Never use the combined `typedef struct x_t { ... } x_t;` form, also not in
`include/elk.h`. Anonymous enums keep their brief directly above them; function-pointer
typedefs and opaque typedefs keep their own brief above the typedef.

## Doxygen constraints

CI installs the distribution package of `ubuntu-latest` (Doxygen 1.15 at the time of writing); use that version
or newer. Doxygen 1.9.8 rejects the literal `@file` comment in `AGENTS.md` and mangles apostrophes in code
spans, so `make docs` fails on it. Markdown titles keep
backticks as `<tt>` text and heading ids are renumbered across pages (`behaviour-2`), which is why the
generator derives its own anchors and only uses Doxygen's ids to resolve links.
