# Site theme

The browser side of the documentation site; the generator is described in [Documentation site](docs.md).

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
