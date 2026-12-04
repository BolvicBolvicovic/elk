/* mogbus docs: page graph. Pages are nodes and links in page bodies are edges
   (window.MOGBUS_GRAPH, written by tools/docs/build.py). A small force layout drawn in SVG:
   local graph (current page plus 1 or 2 hops) or the whole site, drag to pan or move a node,
   wheel to zoom, click a node to open the page. Colors come from the theme's CSS variables.
   Vanilla JS, no dependencies. */
(function () {
  'use strict';
  var doc = document;
  var G = window.MOGBUS_GRAPH;
  var host = doc.querySelector('.graph[data-page]');
  if (!G || !host || !doc.createElementNS) { return; }
  var SVG = 'http://www.w3.org/2000/svg';
  var root = doc.body.getAttribute('data-root') || '';
  var here = host.getAttribute('data-page');
  var cur = -1;
  var adj = G.n.map(function () { return []; });
  G.n.forEach(function (n, i) { if (n[0] === here) { cur = i; } });
  G.e.forEach(function (e) { adj[e[0]].push(e[1]); adj[e[1]].push(e[0]); });
  if (cur < 0) { return; }

  function store(key, val) {
    try {
      if (val === undefined) { return localStorage.getItem(key); }
      localStorage.setItem(key, val);
    } catch (e) { /* storage may be unavailable */ }
    return null;
  }
  function el(tag, attrs, parent) {
    var e = doc.createElementNS(SVG, tag);
    for (var k in attrs) { if (Object.prototype.hasOwnProperty.call(attrs, k)) { e.setAttribute(k, attrs[k]); } }
    if (parent) { parent.appendChild(e); }
    return e;
  }

  /* ---- panel ---- */
  var head = doc.createElement('div');
  head.className = 'graph-head';
  var title = doc.createElement('span');
  title.className = 'graph-title';
  title.textContent = 'Graph';
  head.appendChild(title);
  var MODES = [['1', 'Local', 'Linked pages'], ['2', '2 hops', 'Pages up to two links away'], ['0', 'All', 'Every page']];
  var depth = store('mogbus-graph') || '1';
  if (!MODES.some(function (m) { return m[0] === depth; })) { depth = '1'; }
  var modeBtns = MODES.map(function (m) {
    var b = doc.createElement('button');
    b.type = 'button';
    b.textContent = m[1];
    b.title = m[2];
    b.setAttribute('aria-pressed', m[0] === depth ? 'true' : 'false');
    b.addEventListener('click', function () {
      depth = m[0];
      store('mogbus-graph', depth);
      modeBtns.forEach(function (x, i) { x.setAttribute('aria-pressed', MODES[i][0] === depth ? 'true' : 'false'); });
      build();
    });
    head.appendChild(b);
    return b;
  });
  var maxBtn = doc.createElement('button');
  maxBtn.type = 'button';
  maxBtn.className = 'graph-max';
  maxBtn.textContent = '⤢';
  maxBtn.title = 'Enlarge (Esc closes)';
  maxBtn.setAttribute('aria-label', 'Enlarge the graph');
  head.appendChild(maxBtn);
  var svg = el('svg', { 'class': 'graph-svg', role: 'img', 'aria-label': 'Graph of the pages linked to this one' });
  var gEdges = el('g', {}, svg);
  var gNodes = el('g', {}, svg);
  var gLabels = el('g', {}, svg);
  var hint = doc.createElement('div');
  hint.className = 'graph-hint';
  host.appendChild(head);
  host.appendChild(svg);
  host.appendChild(hint);

  function big(on) {
    doc.body.classList.toggle('graph-big', on);
    maxBtn.setAttribute('aria-pressed', on ? 'true' : 'false');
    view.user = false;
    wake(0.1);
  }
  maxBtn.addEventListener('click', function () { big(!doc.body.classList.contains('graph-big')); });
  doc.addEventListener('keydown', function (ev) {
    if (ev.key === 'Escape' && doc.body.classList.contains('graph-big')) { big(false); }
  });

  /* floating panel (entry and API pages, narrow screens): a round button opens it */
  if (host.closest('.side')) {
    var fab = doc.createElement('button');
    fab.type = 'button';
    fab.className = 'graph-fab';
    fab.title = 'Page graph';
    fab.setAttribute('aria-label', 'Show the page graph');
    fab.setAttribute('aria-expanded', 'false');
    fab.innerHTML = '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true">' +
      '<circle cx="6" cy="7" r="2.4"/><circle cx="18" cy="6" r="2.4"/><circle cx="12" cy="18" r="2.4"/>' +
      '<path d="M8.3 7.6l7.4-1.1M7.2 9.1l3.6 6.8M16.9 8.2l-3.7 7.6"/></svg>';
    fab.addEventListener('click', function () {
      var open = doc.body.classList.toggle('graph-open');
      fab.setAttribute('aria-expanded', open ? 'true' : 'false');
      view.user = false;
      wake(0.1);
    });
    doc.body.appendChild(fab);
  }

  /* ---- graph state ---- */
  var nodes = [];   /* {i, x, y, vx, vy, deg, fx, fy, a, c, t} */
  var links = [];   /* [source node, target node] */
  var byIdx = {};
  var alpha = 0;
  var raf = 0;
  var view = { k: 1, tx: 0, ty: 0, user: false };
  var hover = null;

  function build() {
    var seen = {};
    var order = [cur];
    seen[cur] = 0;
    if (depth === '0') {
      order = G.n.map(function (n, i) { return i; });
      order.forEach(function (i) { seen[i] = 1; });
    } else {
      for (var q = 0; q < order.length; q++) {
        var d = seen[order[q]];
        if (d >= +depth) { continue; }
        adj[order[q]].forEach(function (j) {
          if (!(j in seen)) { seen[j] = d + 1; order.push(j); }
        });
      }
    }
    order.sort(function (a, b) { return a - b; });
    while (gEdges.firstChild) { gEdges.removeChild(gEdges.firstChild); }
    while (gNodes.firstChild) { gNodes.removeChild(gNodes.firstChild); }
    while (gLabels.firstChild) { gLabels.removeChild(gLabels.firstChild); }
    byIdx = {};
    /* deterministic start: a sunflower spiral, the current page in the middle */
    var rest = 0;
    nodes = order.map(function (i) {
      var n = { i: i, vx: 0, vy: 0, deg: 0, fx: null, fy: null };
      if (i === cur) { n.x = 0; n.y = 0; } else {
        rest++;
        var r = 18 * Math.sqrt(rest), t = rest * 2.39996;
        n.x = r * Math.cos(t); n.y = r * Math.sin(t);
      }
      byIdx[i] = n;
      return n;
    });
    links = [];
    G.e.forEach(function (e) {
      var a = byIdx[e[0]], b = byIdx[e[1]];
      if (a && b) { links.push([a, b]); a.deg++; b.deg++; }
    });
    links.forEach(function (l) { l.push(el('line', { 'class': 'ge' }, gEdges)); });
    nodes.forEach(function (n) {
      var info = G.n[n.i];
      var a = el('a', { href: root + info[0] }, gNodes);
      n.a = a;
      n.r = Math.min(9, 3 + Math.sqrt(adj[n.i].length) * 0.9) + (n.i === cur ? 1.5 : 0);
      n.c = el('circle', { r: n.r.toFixed(1), 'class': 'gn k-' + info[3] + (n.i === cur ? ' cur' : '') }, a);
      el('title', {}, n.c).textContent = info[1] + (info[2] ? ' · ' + info[2] : '');
      n.t = el('text', { 'class': 'gl' + (n.i === cur ? ' cur' : '') }, gLabels);
      n.t.textContent = info[1].length > 30 ? info[1].slice(0, 29) + '…' : info[1];
      a.addEventListener('pointerenter', function () { setHover(n); });
      a.addEventListener('pointerleave', function () { setHover(null); });
      a.addEventListener('focus', function () { setHover(n); });
      a.addEventListener('blur', function () { setHover(null); });
      a.addEventListener('click', function (ev) { if (drag && drag.moved) { ev.preventDefault(); } });
      a.addEventListener('pointerdown', function (ev) { startDrag(ev, n); });
    });
    hint.textContent = nodes.length + ' pages · ' + links.length + ' links';
    view.user = false;
    wake(1);
  }

  function setHover(n) {
    hover = n;
    var near = {};
    if (n) {
      near[n.i] = 1;
      adj[n.i].forEach(function (j) { near[j] = 1; });
    }
    svg.classList.toggle('focus', !!n);
    nodes.forEach(function (m) { m.c.classList.toggle('hi', !!n && !!near[m.i]); m.t.classList.toggle('hi', !!n && !!near[m.i]); });
    links.forEach(function (l) { l[2].classList.toggle('hi', !!n && (l[0] === n || l[1] === n)); });
    var info = n ? G.n[n.i] : null;
    hint.textContent = info ? info[1] + (info[2] ? ' · ' + info[2] : '') : nodes.length + ' pages · ' + links.length + ' links';
    draw();
  }

  /* ---- layout: many-body repulsion, springs on links, gentle pull to the centre ---- */
  function tick() {
    var i, j, a, b, dx, dy, d2, f;
    for (i = 0; i < nodes.length; i++) {
      a = nodes[i];
      for (j = i + 1; j < nodes.length; j++) {
        b = nodes[j];
        dx = b.x - a.x; dy = b.y - a.y;
        d2 = dx * dx + dy * dy;
        if (d2 < 1) { dx = 1; dy = 0; d2 = 1; }
        if (d2 > 90000) { continue; }
        f = -260 * alpha / d2;
        a.vx += dx * f; a.vy += dy * f;
        b.vx -= dx * f; b.vy -= dy * f;
      }
    }
    for (i = 0; i < links.length; i++) {
      a = links[i][0]; b = links[i][1];
      dx = b.x + b.vx - a.x - a.vx; dy = b.y + b.vy - a.y - a.vy;
      var l = Math.sqrt(dx * dx + dy * dy) || 1;
      f = (l - 55) / l * alpha / Math.max(1, Math.min(a.deg, b.deg));
      var w = a.deg / (a.deg + b.deg);
      b.vx -= dx * f * w; b.vy -= dy * f * w;
      a.vx += dx * f * (1 - w); a.vy += dy * f * (1 - w);
    }
    for (i = 0; i < nodes.length; i++) {
      a = nodes[i];
      a.vx -= a.x * 0.04 * alpha; a.vy -= a.y * 0.04 * alpha;
      if (a.fx !== null) { a.x = a.fx; a.y = a.fy; a.vx = a.vy = 0; continue; }
      a.vx *= 0.6; a.vy *= 0.6;
      a.x += a.vx; a.y += a.vy;
    }
    alpha *= 0.977;
  }

  function fit(w, h) {
    var x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    nodes.forEach(function (n) {
      x0 = Math.min(x0, n.x); y0 = Math.min(y0, n.y); x1 = Math.max(x1, n.x); y1 = Math.max(y1, n.y);
    });
    var pad = 28;
    var k = Math.min((w - 2 * pad) / Math.max(1, x1 - x0), (h - 2 * pad) / Math.max(1, y1 - y0), 2);
    return { k: k, tx: w / 2 - k * (x0 + x1) / 2, ty: h / 2 - k * (y0 + y1) / 2 };
  }

  function draw() {
    var w = svg.clientWidth, h = svg.clientHeight;
    if (!w || !h) { return false; }
    var f = fit(w, h);
    if (!view.user) { view.k = f.k; view.tx = f.tx; view.ty = f.ty; }
    var k = view.k, tx = view.tx, ty = view.ty;
    /* every label only when each node has room for one (screen area per node, zoom included);
       otherwise the current page, and the hovered page with its neighbours when they are few */
    var room = w * h / Math.max(1, nodes.length) * (k / f.k) * (k / f.k);
    var labels = room >= 6000;
    var near = hover ? adj[hover.i].filter(function (j) { return byIdx[j]; }) : [];
    var nearLabels = near.length <= 12;
    links.forEach(function (l) {
      l[2].setAttribute('x1', (l[0].x * k + tx).toFixed(1)); l[2].setAttribute('y1', (l[0].y * k + ty).toFixed(1));
      l[2].setAttribute('x2', (l[1].x * k + tx).toFixed(1)); l[2].setAttribute('y2', (l[1].y * k + ty).toFixed(1));
    });
    nodes.forEach(function (n) {
      var x = n.x * k + tx, y = n.y * k + ty;
      n.c.setAttribute('cx', x.toFixed(1)); n.c.setAttribute('cy', y.toFixed(1));
      var show = labels || n.i === cur || n === hover || (nearLabels && near.indexOf(n.i) >= 0);
      n.t.style.display = show ? '' : 'none';
      if (show) { n.t.setAttribute('x', x.toFixed(1)); n.t.setAttribute('y', (y + n.r + 12).toFixed(1)); }
    });
    return true;
  }

  function frame() {
    raf = 0;
    if (!draw()) { return; }  /* hidden: resume when shown (ResizeObserver or the buttons) */
    for (var s = 0; s < 3 && alpha > 0.002; s++) { tick(); }
    draw();
    if (alpha > 0.002) { raf = window.requestAnimationFrame(frame); }
  }
  function wake(a) {
    alpha = Math.max(alpha, a);
    if (!raf) { raf = window.requestAnimationFrame(frame); }
  }

  /* ---- interaction: drag a node or the background, wheel to zoom, double click to refit ---- */
  var drag = null;
  function toGraph(ev) {
    var r = svg.getBoundingClientRect();
    return [(ev.clientX - r.left - view.tx) / view.k, (ev.clientY - r.top - view.ty) / view.k];
  }
  function startDrag(ev, n) {
    if (ev.button !== 0) { return; }
    ev.stopPropagation();
    drag = { n: n, x: ev.clientX, y: ev.clientY, moved: false };
  }
  svg.addEventListener('pointerdown', function (ev) {
    if (ev.button !== 0 || drag) { return; }
    drag = { n: null, x: ev.clientX, y: ev.clientY, tx: view.tx, ty: view.ty, moved: false };
    svg.setPointerCapture(ev.pointerId);
  });
  svg.addEventListener('pointermove', function (ev) {
    if (!drag) { return; }
    var dx = ev.clientX - drag.x, dy = ev.clientY - drag.y;
    if (!drag.moved && dx * dx + dy * dy < 16) { return; }
    if (!drag.moved) {
      drag.moved = true;
      svg.classList.add('dragging');
      if (drag.n) { svg.setPointerCapture(ev.pointerId); }
    }
    if (drag.n) {
      var p = toGraph(ev);
      drag.n.fx = p[0]; drag.n.fy = p[1];
      view.user = true;
      wake(0.3);
    } else {
      view.user = true;
      view.tx = drag.tx + dx; view.ty = drag.ty + dy;
      draw();
    }
  });
  function endDrag() {
    if (!drag) { return; }
    if (drag.n) { drag.n.fx = drag.n.fy = null; }
    svg.classList.remove('dragging');
    var d = drag;
    /* keep the flag for the click that follows a drag, then forget it */
    window.setTimeout(function () { if (drag === d) { drag = null; } }, 0);
  }
  svg.addEventListener('pointerup', endDrag);
  svg.addEventListener('pointercancel', endDrag);
  svg.addEventListener('wheel', function (ev) {
    ev.preventDefault();
    var r = svg.getBoundingClientRect();
    var mx = ev.clientX - r.left, my = ev.clientY - r.top;
    var k = Math.max(0.1, Math.min(8, view.k * Math.exp(-ev.deltaY * 0.0015)));
    view.tx = mx - (mx - view.tx) * k / view.k;
    view.ty = my - (my - view.ty) * k / view.k;
    view.k = k;
    view.user = true;
    draw();
  }, { passive: false });
  svg.addEventListener('dblclick', function () { view.user = false; draw(); });

  if (window.ResizeObserver) {
    new ResizeObserver(function () { if (svg.clientWidth) { wake(0.05); } }).observe(svg);
  } else {
    window.addEventListener('resize', function () { wake(0.05); });
  }
  build();
})();
