/* The graph of what runs: one column per kind of node (clients, servers, devices, remotes), a card
   per node and a line from a card to each card it links to. Shared by the web UI and the playground,
   which loads this file as it is (docs/dev/webui.md), so it uses nothing but dom.
   Exports: create(host, empty) turns element host into a graph and returns { render(columns),
   redraw() }; empty is the text shown while no column has a card.
   A column is { title, cards }, a card { id, kind, title, links, lines, count, bad, on, head, body,
   log, open }:
   - id: unique in the graph; links: ids of the cards of later columns it has a line to;
   - kind: "client", "server", "device" or "remote", which colours the card;
   - lines: text lines under the title, a string or { text, cls } ("mono", "faint");
   - count: a traffic counter: a card whose count grew since the previous render is busy, and so
     are its lines;
   - bad: a failing node; on: the selected node;
   - head, body: element lists the host adds after the title and under the lines;
   - log: lines { level, text } shown newest first in a scrolled box ("info", "ok", "warn", "error");
   - open: called on a click on the card outside its controls (give the card a head button too, for
     the keyboard).
   A card that holds the focus or an open <details> is kept as it is and never leaves the page, so
   a form in it (even an open dropdown) survives the next render. */
const graph = (function (dom) {
  var el = dom.el;

  function create(host, empty) {
    var lines = dom.svg("svg", { "class": "graph-lines", "aria-hidden": "true" });
    var cols = el("div", undefined, "graph-cols");
    var none = el("p", empty, "graph-empty");
    var counts = {}, cards = {}, columnDivs = {}, current = [];

    function busy(c) {
      var was = counts[c.id];
      counts[c.id] = c.count;
      return c.count !== undefined && was !== undefined && c.count > was;
    }
    function card(c, hot) {
      var old = cards[c.id];
      var n;
      if (old && (old.contains(document.activeElement) || old.querySelector("details[open]"))) {
        n = old;
      } else {
        n = el("article", undefined, "graph-card graph-" + c.kind);
        var h = el("h4", c.title);
        (c.head || []).forEach(function (x) { h.appendChild(x); });
        n.appendChild(h);
        (c.lines || []).forEach(function (l) {
          n.appendChild(typeof l === "string" ? el("p", l) : el("p", l.text, l.cls));
        });
        (c.body || []).forEach(function (x) { n.appendChild(x); });
        if (c.open) {
          n.classList.add("graph-open-card");
          n.addEventListener("click", function (e) {
            if (!e.target.closest("button, a, input, select, textarea, summary, label")) { c.open(); }
          });
        }
        if (c.log && c.log.length) {
          var ol = el("ol", undefined, "graph-log");
          ol.setAttribute("aria-label", "Log of " + c.title);
          for (var i = c.log.length - 1; i >= 0; i--) { ol.appendChild(el("li", c.log[i].text, "graph-log-" + c.log[i].level)); }
          n.appendChild(ol);
        }
      }
      n.classList.toggle("busy", hot);
      n.classList.toggle("bad", Boolean(c.bad));
      n.classList.toggle("on", Boolean(c.on));
      return n;
    }
    /* The lines, from the right edge of a card to the top left of each card it links to. */
    function redraw() {
      var box = host.getBoundingClientRect();
      var dx = host.scrollLeft - box.left, dy = host.scrollTop - box.top;
      dom.clear(lines);
      lines.setAttribute("width", String(host.scrollWidth));
      lines.setAttribute("height", String(host.scrollHeight));
      current.forEach(function (c) {
        var from = cards[c.id];
        (c.links || []).forEach(function (id) {
          var to = cards[id];
          if (!from || !to || !from.isConnected || !to.isConnected) { return; }
          var a = from.getBoundingClientRect(), b = to.getBoundingClientRect();
          var x1 = a.right + dx, y1 = a.top + a.height / 2 + dy;
          var x2 = b.left + dx, y2 = b.top + 24 + dy;
          var p = dom.svg("path", { d: "M" + x1 + "," + y1 + " C" + (x1 + 40) + "," + y1 + " " + (x2 - 40) + "," + y2 + " " + x2 + "," + y2 });
          if (from.classList.contains("busy") || to.classList.contains("busy")) { p.setAttribute("class", "busy"); }
          lines.appendChild(p);
        });
      });
    }
    /* Makes the children of parent exactly want, in order, without moving a child that stays:
       detaching a kept card would close its open <select> and drop its focus. */
    function place(parent, want) {
      Array.prototype.slice.call(parent.children).forEach(function (x) {
        if (want.indexOf(x) < 0) { parent.removeChild(x); }
      });
      want.forEach(function (x, i) {
        if (parent.children[i] !== x) { parent.insertBefore(x, parent.children[i] || null); }
      });
    }
    /* Draws the columns that have cards; the lines follow on the next frame, once laid out. */
    function render(columns) {
      var next = {}, nextColumns = {}, shown = [];
      current = [];
      columns.forEach(function (col) {
        if (!col.cards.length) { return; }
        var div = columnDivs[col.title];
        if (!div) {
          div = el("div", undefined, "graph-col");
          div.appendChild(el("h3", col.title));
          div.appendChild(el("div"));
        }
        place(div.lastChild, col.cards.map(function (c) {
          next[c.id] = card(c, busy(c));
          current.push(c);
          return next[c.id];
        }));
        nextColumns[col.title] = div;
        shown.push(div);
      });
      place(cols, shown);
      cards = next;
      columnDivs = nextColumns;
      none.hidden = current.length > 0;
      requestAnimationFrame(redraw);
    }

    host.classList.add("graph");
    host.appendChild(lines);
    host.appendChild(cols);
    host.appendChild(none);
    window.addEventListener("resize", redraw);
    host.addEventListener("scroll", redraw);
    return { render: render, redraw: redraw };
  }

  return { create: create };
}(dom));
