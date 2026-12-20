/* Plot: up to MAX points (series) drawn over a time window, with zoom, pan, a history scrollbar, a
   measured band and a legend. A series is { space, pt, c (colour index), buf (samples {t, v}), last
   (text of the last value) }; poll.js fills buf through sample().
   Exports MAX, init(hooks), series(), find(space, address), toggle(space, pt, on), addAll(space, pts),
   sample(ser, t, v, text), draw(), reset(), freeze(), lanes(n, total, collapsed), areaFor(n, ncollapsed), yrange(lo, hi, intervals),
   laneScale(ser, lo, hi, intervals) (the pure layout and scales of the lanes), toCsv(series, from, to, origin) (the pure
   text of the CSV download), tickLabel(v, step) and tickMargin(texts) (the axis labels and the margin they need).
   hooks: refresh() (read the values now), changed() (the selection changed). */
const plot = (function (dom, codec, session) {
  const MAX = 8, KEEP = 30000, WINDOW_MS = 300000;
  const GAP = 16, LANE_MIN = 96, AREA_MIN = 240, AREA_MAX = 780, COLLAPSED = 22;   /* lanes: gap, least height each, bounds of the expanded part, height of a collapsed lane (px) */
  const WINDOWS = [1000, 2000, 5000, 10000, 30000, 60000, 120000, 300000];
  const TSTEPS = [1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 15000, 30000, 60000, 120000, 300000, 600000];
  var $ = dom.$, el = dom.el, clear = dom.clear, svg = dom.svg;
  var hooks = null, sel = [], win = 4;
  var origin = Date.now(), live = true, viewEnd = 0, meas = null, geo = null, drag = null, scrolling = false;

  function series() { return sel; }
  function find(space, address) {
    for (var i = 0; i < sel.length; i++) {
      if (sel[i].space === space && sel[i].pt.address === address) { return sel[i]; }
    }
    return null;
  }
  /* Adds a series in the first free colour; false when MAX are already plotted. */
  function push(space, pt) {
    var i, used = {};
    if (sel.length >= MAX) { return false; }
    sel.forEach(function (x) { used[x.c] = true; });
    for (i = 0; used[i]; i++) { }
    if (!sel.length) { origin = nowT(); }
    sel.push(Object.assign({ space: space, pt: pt, c: i, buf: [], last: "", collapsed: false, ymode: "auto", ymin: "", ymax: "" }, stored()[space + " " + pt.address]));
    return true;
  }
  function changed() { hooks.changed(); updateMeasure(); requestDraw(); }
  /* A Plot checkbox of the table. */
  function toggle(space, pt, on) {
    var ser = find(space, pt.address);
    if (!on) {
      if (ser) { sel.splice(sel.indexOf(ser), 1); }
    } else if (!ser) {
      if (push(space, pt)) { dom.say("message", "", false); hooks.refresh(); }
      else { dom.say("message", "At most " + MAX + " points can be plotted; remove one first"); }
    }
    changed();
  }
  /* Plots the points pts of space that are not yet; returns how many did not fit. */
  function addAll(space, pts) {
    var added = 0, skipped = 0;
    pts.forEach(function (pt) {
      if (find(space, pt.address) !== null) { return; }
      if (push(space, pt)) { added++; } else { skipped++; }
    });
    if (added) { hooks.refresh(); }
    changed();
    return skipped;
  }
  /* Device change: no series, the clock restarts. */
  function reset() {
    sel = [];
    origin = Date.now();
    meas = null;
    updateMeasure();
    requestDraw();
  }
  function sample(ser, t, v, text) {
    ser.buf.push({ t: t, v: v });
    /* Trim in batches: a shift() per sample would be quadratic at 10 ms. */
    if (ser.buf.length > KEEP + 500 || ser.buf[0].t < t - WINDOW_MS - 5000) {
      var cut = Math.max(0, ser.buf.length - KEEP), n = 0;
      while (n < ser.buf.length && ser.buf[n].t < t - WINDOW_MS) { n++; }
      ser.buf.splice(0, Math.max(cut, n));
    }
    ser.last = text;
  }

  function fmt(v) { return String(Number(v.toPrecision(6))); }
  /* The text of an axis tick at value v on a scale whose step is `step`: as many decimals as the step needs,
     in full (a counter of 12 345 679 000 is not cut short or rounded to a power); only a number beyond 1e15
     falls back to an exponent. */
  function tickLabel(v, step) {
    var d = step >= 1 ? 0 : Math.min(8, Math.ceil(-Math.log10(step) - 1e-9));
    if (Math.abs(v) >= 1e15) { return v.toExponential(3); }
    return v.toFixed(d);
  }
  /* The width in pixels the left margin needs for these labels (texts): 11 px type, plus room before the plot. */
  function tickMargin(texts) {
    var w = 0;
    texts.forEach(function (t) { w = Math.max(w, t.length); });
    return Math.max(56, Math.ceil(w * 6.6) + 12);
  }
  /* Round tick step (1, 2 or 5 times a power of ten) giving about n intervals over span. */
  function nice(span, n) {
    var raw = span / n, mag = Math.pow(10, Math.floor(Math.log10(raw))), f = raw / mag;
    return (f <= 1 ? 1 : f <= 2 ? 2 : f <= 5 ? 5 : 10) * mag;
  }
  function fmtSpan(ms) { return ms >= 60000 ? ms / 60000 + " min" : ms / 1000 + " s"; }
  function pad(n, w) { return String(n).padStart(w || 2, "0"); }
  /* Elapsed time since the plot started (origin): m:ss, h:mm:ss from one hour, with milliseconds when asked. */
  function fmtClock(t, ms) {
    var e = Math.max(0, Math.round(t - origin)), sec = Math.floor(e / 1000), h = Math.floor(sec / 3600), m = Math.floor(sec % 3600 / 60);
    return (h ? h + ":" + pad(m) : String(m)) + ":" + pad(sec % 60) + (ms ? "." + pad(e % 1000, 3) : "");
  }
  function fmtDur(ms) {
    var t;
    if (ms < 1000) { return Math.round(ms) + " ms"; }
    if (ms < 60000) { return (ms / 1000).toFixed(3) + " s"; }
    t = Math.round(ms / 100);
    return Math.floor(t / 600) + ":" + pad(Math.floor(t % 600 / 10)) + "." + t % 10 + " min";
  }
  function tstep(span) {
    var k = 0;
    while (k < TSTEPS.length - 1 && TSTEPS[k] * 6 < span) { k++; }
    return TSTEPS[k];
  }
  function nearest(buf, t) {
    var a = 0, b = buf.length, m;
    if (!b) { return null; }
    while (a < b) { m = (a + b) >> 1; if (buf[m].t < t) { a = m + 1; } else { b = m; } }
    return a > 0 && (a === buf.length || t - buf[a - 1].t <= buf[a].t - t) ? buf[a - 1] : buf[a];
  }

  function setWindow(i, f) {
    var tA = viewEnd - WINDOWS[win] * (1 - f), j = Math.max(0, Math.min(WINDOWS.length - 1, i));
    /* Not live: the time under the anchor (fraction f of the plot width) stays put; live: the right edge stays at now. */
    win = j;
    if (!live) { viewEnd = tA + WINDOWS[win] * (1 - f); clampView(); }
    try { localStorage.setItem("elk.window", String(WINDOWS[win])); } catch (e) { /* storage unavailable */ }
    $("winlabel").textContent = "window " + fmtSpan(WINDOWS[win]);
    $("zoomin").disabled = win === 0;
    $("zoomout").disabled = win === WINDOWS.length - 1;
    requestDraw();
  }

  /* The plot shows a window ending at viewEnd. Live follows now (the strip chart: data enters on the right);
     any manual pan leaves live mode and the view then stays at fixed absolute times while samples keep arriving.
     Drawing is decoupled from sampling: samples, pans and zoom only mark the chart dirty, and one animation
     frame draws it; only live mode redraws every frame to keep sliding. */
  var raf = null, dirty = false, frozenNow = 0;
  function sliding() { return session.view === "plot" && !session.paused && live && !document.hidden && sel.length > 0; }
  function frame() {
    raf = null;
    if (dirty || sliding()) { dirty = false; drawPlot(); }
    if (sliding()) { raf = requestAnimationFrame(frame); }
  }
  function requestDraw() {
    dirty = true;
    if (raf === null) { raf = requestAnimationFrame(frame); }
  }
  /* Pause or resume: while paused the time stands still at the moment of the click. */
  function freeze() { frozenNow = Date.now(); requestDraw(); }
  function nowT() { return session.paused ? frozenNow : Date.now(); }
  function oldestT() {
    var o = null;
    sel.forEach(function (ser) { if (ser.buf.length && (o === null || ser.buf[0].t < o)) { o = ser.buf[0].t; } });
    return o;
  }
  /* Earliest right edge that keeps the view inside the kept history. */
  function lowEnd() { var o = oldestT(), n = nowT(); return o === null ? n : Math.min(o + WINDOWS[win], n); }
  function clampView() {
    if (live) { return; }
    viewEnd = Math.max(viewEnd, lowEnd());
    if (viewEnd >= nowT()) { live = true; }
  }
  function syncLive() {
    $("live").setAttribute("aria-pressed", String(live));
    requestDraw();
  }
  function panBy(dt) {
    if (live) { viewEnd = nowT(); live = false; }
    viewEnd += dt;
    clampView();
    syncLive();
  }
  function goLive() { live = true; syncLive(); }

  /* The measured band: elapsed time and, per plotted series, the nearest sample at both edges. */
  function updateMeasure() {
    var m = $("measure");
    clear(m);
    m.className = meas ? "" : "muted";
    if (!meas) { m.textContent = "Drag on the chart to measure a time span; Esc clears"; return; }
    m.appendChild(el("div", "Δt = " + fmtDur(meas.b - meas.a) + "   (" + fmtClock(meas.a, true) + " → " + fmtClock(meas.b, true) + ")"));
    sel.forEach(function (ser) {
      var pa = nearest(ser.buf, meas.a), pb = nearest(ser.buf, meas.b), row = el("div", "", "item"), sw = el("span", "", "sw"), txt;
      sw.style.background = "var(--c" + ser.c + ")";
      if (pa && pb && pa.v !== null && pb.v !== null) {
        txt = ser.space + " " + ser.pt.address + ": " + fmt(pa.v) + " → " + fmt(pb.v) + "  (Δ " + (pb.v - pa.v > 0 ? "+" : "") + fmt(Number((pb.v - pa.v).toPrecision(10))) + ")";
      } else { txt = ser.space + " " + ser.pt.address + ": no sample"; }
      row.appendChild(sw);
      row.appendChild(el("span", txt));
      m.appendChild(row);
    });
  }
  function clearMeasure() { meas = null; updateMeasure(); requestDraw(); }
  function timeAt(clientX) {
    var r = $("plot").getBoundingClientRect(), x = (clientX - r.left) * geo.W / r.width;
    return geo.t0 + Math.max(0, Math.min(1, (x - geo.L) / geo.plotW)) * geo.span;
  }

  /* Rebuilt only when the selection changes, so a click on a remove button is never lost to a redraw. */
  var legendKey = null;
  function buildLegend() {
    var legend = $("legend");
    clear(legend);
    legendKey = sel.map(function (x) { return x.space + x.pt.address; }).join();
    sel.forEach(function (ser) {
      var item = el("span", "", "item"), sw = el("span", "", "sw"), rm = el("button", "×");
      sw.style.background = "var(--c" + ser.c + ")";
      item.appendChild(sw);
      var fold = el("button", ser.collapsed ? "▸" : "▾"), mode = el("select"), lo = el("input"), hi = el("input");
      fold.type = "button";
      fold.setAttribute("aria-label", "Collapse or expand the lane of " + ser.space + " " + ser.pt.address);
      fold.addEventListener("click", function () {
        ser.collapsed = !ser.collapsed;
        fold.textContent = ser.collapsed ? "▸" : "▾";
        remember();
        requestDraw();
      });
      item.appendChild(fold);
      item.appendChild(el("span", ser.space + " " + ser.pt.address + " (" + ser.pt.type + ")" + (ser.pt.unit ? " " + ser.pt.unit : "")));
      ser.valEl = el("span", "-", "num");
      item.appendChild(ser.valEl);
      [["auto", "y: auto"], ["fixed", "y: min/max"], ["point", "y: point range"]].forEach(function (m) {
        var o = el("option", m[1]);
        o.value = m[0];
        o.disabled = m[0] === "point" && !(typeof ser.pt.min === "number" && typeof ser.pt.max === "number");
        o.selected = ser.ymode === m[0];
        mode.appendChild(o);
      });
      mode.setAttribute("aria-label", "Vertical range of " + ser.space + " " + ser.pt.address);
      [[lo, "ymin", "min"], [hi, "ymax", "max"]].forEach(function (f) {
        f[0].value = ser[f[1]];
        f[0].size = 5;
        f[0].placeholder = f[2];
        f[0].hidden = ser.ymode !== "fixed";
        f[0].setAttribute("aria-label", "Lane " + f[2] + " of " + ser.space + " " + ser.pt.address);
        f[0].addEventListener("input", function () { ser[f[1]] = f[0].value.trim(); remember(); requestDraw(); });
      });
      mode.addEventListener("change", function () {
        ser.ymode = mode.value;
        lo.hidden = hi.hidden = ser.ymode !== "fixed";
        remember();
        requestDraw();
      });
      item.appendChild(mode);
      item.appendChild(lo);
      item.appendChild(hi);
      rm.type = "button";
      rm.setAttribute("aria-label", "Remove " + ser.space + " " + ser.pt.address + " from the plot");
      rm.addEventListener("click", function () {
        sel.splice(sel.indexOf(ser), 1);
        changed();
      });
      item.appendChild(rm);
      legend.appendChild(item);
    });
  }

  /* The y scale of the lane of ser for data from lo to hi (null: none): its fixed bounds or the point's
     (range ...) when the lane says so and they make a range, else fitted to the data. */
  function laneScale(ser, lo, hi, intervals) {
    var a = ser.ymin === "" ? NaN : Number(ser.ymin), b = ser.ymax === "" ? NaN : Number(ser.ymax);
    if (ser.ymode === "point" && typeof ser.pt.min === "number" && typeof ser.pt.max === "number") { a = ser.pt.min; b = ser.pt.max; }
    else if (ser.ymode !== "fixed") { return yrange(lo, hi, intervals); }
    if (!(a < b)) { return yrange(lo, hi, intervals); }
    return { lo: a, hi: b, step: nice(b - a, intervals) };
  }
  /* What the lanes remember per device and point (collapsed, y mode and bounds), in the browser's storage. */
  function stored() {
    try { return JSON.parse(localStorage.getItem("elk.lanes." + session.unit)) || {}; } catch (e) { return {}; }
  }
  function remember() {
    var o = {};
    sel.forEach(function (x) { o[x.space + " " + x.pt.address] = { collapsed: x.collapsed, ymode: x.ymode, ymin: x.ymin, ymax: x.ymax }; });
    try { localStorage.setItem("elk.lanes." + session.unit, JSON.stringify(Object.assign(stored(), o))); } catch (e) { /* storage unavailable */ }
  }
  /* The lanes of a plot area `total` pixels high: n bands GAP apart, as [{ top, bottom }] offsets from the top of
     the area. A lane flagged in `collapsed` (an array of booleans, optional) is COLLAPSED high; the others share
     what is left equally. */
  function lanes(n, total, collapsed) {
    var out = [], ncol = 0, i, y = 0, h;
    for (i = 0; i < n; i++) { if (collapsed && collapsed[i]) { ncol++; } }
    h = n > ncol ? (total - GAP * (n - 1) - COLLAPSED * ncol) / (n - ncol) : 0;
    for (i = 0; i < n; i++) {
      var lh = collapsed && collapsed[i] ? COLLAPSED : h;
      out.push({ top: y, bottom: y + lh });
      y += lh + GAP;
    }
    return out;
  }
  /* The height of the area for n lanes of which ncol are collapsed. */
  function areaFor(n, ncol) {
    var ex = n - ncol, h = ex ? Math.min(AREA_MAX, Math.max(ex === 1 ? AREA_MIN : 0, ex * LANE_MIN)) : 0;
    return h + COLLAPSED * ncol + GAP * Math.max(0, n - 1);
  }
  /* The y scale of one lane, from the smallest and largest value in view (null when it has none): round
     bounds on a round step, about `intervals` of them; a flat line gets a unit either side. */
  function yrange(lo, hi, intervals) {
    var step;
    if (lo === null || lo > hi) { lo = 0; hi = 1; }
    if (lo === hi) { lo -= 1; hi += 1; }
    step = nice(hi - lo, intervals);
    lo = Math.floor(lo / step) * step;
    hi = Math.ceil(hi / step) * step;
    if (lo === hi) { hi = lo + step; }
    return { lo: lo, hi: hi, step: step };
  }

  function drawPlot() {
    var host = $("plot"), W = Math.max(320, host.clientWidth || 720), L = 56, R = 10, T = 10, B = 24;
    var ncol = sel.filter(function (x) { return x.collapsed; }).length, area = areaFor(sel.length, ncol), H = T + area + B;
    var span = WINDOWS[win], end, t0, s, i, y, step, plotW = W - L - R;
    var all = [], low, wasLive = live, lastX = -1e9, lane, ext = [];
    if (session.view !== "plot") { return; }
    geo = null;
    clampView();
    if (live !== wasLive) { $("live").setAttribute("aria-pressed", String(live)); }
    end = live ? nowT() : viewEnd;
    t0 = end - span;
    low = lowEnd();
    $("pscroll").disabled = !sel.length;
    $("pscroll").max = Math.max(0, nowT() - low);
    if (!scrolling) { $("pscroll").value = live ? Math.max(0, nowT() - low) : viewEnd - low; }
    $("vrange").textContent = sel.length ? fmtClock(t0, span <= 5000) + " – " + fmtClock(end, span <= 5000) : "";
    clear(host);
    if (legendKey !== sel.map(function (x) { return x.space + x.pt.address; }).join()) { buildLegend(); }
    sel.forEach(function (ser) { ser.valEl.textContent = ser.last === "" ? "-" : ser.last; });
    if (!sel.length) { host.appendChild(el("p", "Tick Plot on points in the table, or add one below, to plot them", "muted")); return; }
    geo = { L: L, W: W, plotW: plotW, t0: t0, span: span };
    lane = lanes(sel.length, area, sel.map(function (x) { return x.collapsed; }));
    function px(t) { return L + (t - t0) / span * plotW; }
    /* One pass per series: the visible samples, reduced to the minimum and maximum of every pixel column,
       and the smallest and largest value of the lane's own y scale. */
    sel.forEach(function (ser) {
      var buf = ser.buf, a = 0, b = buf.length, m, segs = [], cur = null, col = -1, mn = null, mx = null, p, x, e = { lo: null, hi: null };
      while (a < b) { m = (a + b) >> 1; if (buf[m].t < t0) { a = m + 1; } else { b = m; } }
      function flush() {
        if (mn === null) { return; }
        if (mn === mx) { cur.push(mn); }
        else if (mn.t < mx.t) { cur.push(mn, mx); }
        else { cur.push(mx, mn); }
        mn = mx = null;
      }
      for (; a < buf.length && buf[a].t <= end; a++) {
        p = buf[a];
        if (p.v === null) { flush(); cur = null; col = -1; continue; }
        if (!cur) { cur = []; segs.push(cur); }
        x = Math.floor(px(p.t));
        if (x !== col) { flush(); col = x; mn = mx = p; }
        else { if (p.v < mn.v) { mn = p; } if (p.v > mx.v) { mx = p; } }
        if (e.lo === null || p.v < e.lo) { e.lo = p.v; }
        if (e.hi === null || p.v > e.hi) { e.hi = p.v; }
      }
      flush();
      all.push(segs);
      ext.push(e);
    });
    s = svg("svg", { viewBox: "0 0 " + W + " " + H, role: "img", "aria-label": "Plot of the selected points, one lane each, " + fmtSpan(span) + " window" });
    /* The lanes: own y scale, grid and ticks, a title in the corner; the lines are drawn after the shared time grid. */
    /* The scales and their tick labels come first: the left margin is as wide as the widest label. */
    var scales = sel.map(function (ser, n) { return laneScale(ser, ext[n].lo, ext[n].hi, Math.max(2, Math.round((lane[n].bottom - lane[n].top) / 34))); });
    var ticks = scales.map(function (r, n) {
      var out = [];
      for (i = 0; !sel[n].collapsed && r.lo + i * r.step <= r.hi + r.step / 2; i++) { out.push({ y: r.lo + i * r.step, text: tickLabel(r.lo + i * r.step, r.step) }); }
      return out;
    });
    L = tickMargin([].concat.apply([], ticks).map(function (t) { return t.text; }));
    plotW = W - L - R;
    geo.L = L;
    geo.plotW = plotW;
    var py = sel.map(function (ser, n) {
      var top = T + lane[n].top, bot = T + lane[n].bottom, r = scales[n];
      var g = svg("g", { "class": "lane" });
      g.appendChild(svg("rect", { x: L, y: top, width: plotW, height: bot - top, "class": "lanebox" }));
      ticks[n].forEach(function (t) {
        var ty = top + (r.hi - t.y) / (r.hi - r.lo) * (bot - top);
        g.appendChild(svg("line", { x1: L, x2: W - R, y1: ty, y2: ty, "class": "grid" }));
        g.appendChild(svg("text", { x: L - 4, y: ty + 4, "text-anchor": "end", "class": "tick" }, t.text));
      });
      var title = svg("text", { x: L + 6, y: top + 13, "class": "lanetitle" }, ser.space + " " + ser.pt.address + " (" + ser.pt.type + ")" + (ser.pt.unit ? " · " + ser.pt.unit : "") + (ser.ymode === "auto" ? "" : " · y " + (ser.ymode === "point" ? "range" : "fixed")));
      title.style.fill = "var(--c" + ser.c + ")";
      g.appendChild(title);
      s.appendChild(g);
      return function (v) { return top + (r.hi - v) / (r.hi - r.lo) * (bot - top); };
    });
    /* Gridlines sit at multiples of the step counted from the plot start, so they stay with the data. */
    step = tstep(span);
    var xlabels = [], nowLabel = null;
    for (i = Math.ceil((t0 - origin) / step); origin + i * step <= end; i++) {
      var tt = origin + i * step, x = px(tt);
      if (x < L) { continue; }
      s.appendChild(svg("line", { x1: x, x2: x, y1: T, y2: H - B, "class": "grid" }));
      if (tt >= origin && x < W - R && x - lastX >= (step < 1000 ? 84 : 62)) {
        lastX = x;
        xlabels.push(s.appendChild(svg("text", { x: x, y: H - 8, "text-anchor": "middle", "class": "tick" }, fmtClock(tt, step < 1000))));
      }
    }
    if (live) {
      s.appendChild(svg("line", { x1: W - R, x2: W - R, y1: T, y2: H - B, "class": "nowline" }));
      nowLabel = s.appendChild(svg("text", { x: W - R, y: H - 8, "text-anchor": "end", "class": "tick" }, "now"));
    }
    if (meas) {
      var xa = px(meas.a), xb = px(meas.b);
      if (xb > L && xa < W - R) {
        s.appendChild(svg("rect", { x: Math.max(L, xa), y: T, width: Math.min(W - R, xb) - Math.max(L, xa), height: H - T - B, "class": "band" }));
        if (xa >= L) { s.appendChild(svg("line", { x1: xa, x2: xa, y1: T, y2: H - B, "class": "edge" })); }
        if (xb <= W - R) { s.appendChild(svg("line", { x1: xb, x2: xb, y1: T, y2: H - B, "class": "edge" })); }
      }
    }
    sel.forEach(function (ser, n) {
      var color = "var(--c" + ser.c + ")", bit = codec.isBit(ser.space), ypx = py[n];
      if (ser.collapsed) { return; }
      all[n].forEach(function (seg) {
        var e, k, d;
        if (seg.length === 1) {
          e = svg("circle", { cx: px(seg[0].t), cy: ypx(seg[0].v), r: 2 });
          e.style.fill = color;
        } else {
          d = "M" + px(seg[0].t).toFixed(1) + " " + ypx(seg[0].v).toFixed(1);
          for (k = 1; k < seg.length; k++) {
            if (bit) { d += "H" + px(seg[k].t).toFixed(1) + "V" + ypx(seg[k].v).toFixed(1); }
            else { d += "L" + px(seg[k].t).toFixed(1) + " " + ypx(seg[k].v).toFixed(1); }
          }
          e = svg("path", { d: d, "class": "line" });
          e.style.stroke = color;
        }
        s.appendChild(e);
      });
    });
    host.appendChild(s);
    /* Measured once attached: a time label within 8 px of the "now" label (or the right edge) is dropped. */
    var xlimit = W - R - (nowLabel ? nowLabel.getComputedTextLength() : 0) - 8;
    xlabels.forEach(function (t) {
      if (Number(t.getAttribute("x")) + t.getComputedTextLength() / 2 > xlimit) { s.removeChild(t); }
    });
  }

  /* CSV text of the series: a time column (seconds since the plot started, to the millisecond) and one column
     per series named "space address name (unit)"; a row per instant any series has a sample in [from, to], and
     an empty cell where another series has none or a read failed. Fields with a comma, quote or line break
     are quoted. */
  function toCsv(list, from, to, t0) {
    var q = function (x) { return /[",\r\n]/.test(x) ? '"' + x.replace(/"/g, '""') + '"' : x; };
    var rows = {}, times = [];
    list.forEach(function (ser, n) {
      ser.buf.forEach(function (p) {
        if (p.t < from || p.t > to) { return; }
        if (!rows[p.t]) { rows[p.t] = []; times.push(p.t); }
        rows[p.t][n] = p.v === null ? "" : String(p.v);
      });
    });
    times.sort(function (a, b) { return a - b; });
    return ["time_s"].concat(list.map(function (ser) {
      return q(ser.space + " " + ser.pt.address + " " + (ser.pt.name || "") + (ser.pt.unit ? " (" + ser.pt.unit + ")" : ""));
    })).join(",") + "\r\n" + times.map(function (t) {
      var r = rows[t], cells = [((t - t0) / 1000).toFixed(3)], n;
      for (n = 0; n < list.length; n++) { cells.push(r[n] === undefined ? "" : r[n]); }
      return cells.join(",");
    }).join("\r\n") + (times.length ? "\r\n" : "");
  }
  /* Downloads the visible window or all the kept samples as plot.csv (a Blob; nothing is sent anywhere). */
  function download(all) {
    var a = el("a"), url, from = all ? -Infinity : (geo ? geo.t0 : -Infinity), to = all ? Infinity : (geo ? geo.t0 + geo.span : Infinity);
    if (!sel.length) { dom.say("message", "Nothing is plotted yet"); return; }
    url = URL.createObjectURL(new Blob([toCsv(sel, from, to, origin)], { type: "text/csv" }));
    a.href = url;
    a.download = "plot.csv";
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
    setTimeout(function () { URL.revokeObjectURL(url); }, 1000);
  }

  function init(h) {
    var saved = null, wheelAt = 0, plotEl = $("plot");
    hooks = h;
    try { saved = Number(localStorage.getItem("elk.window")); } catch (e) { saved = null; }
    if (WINDOWS.indexOf(saved) >= 0) { win = WINDOWS.indexOf(saved); }
    $("csv_win").addEventListener("click", function () { download(false); });
    $("csv_all").addEventListener("click", function () { download(true); });
    $("zoomin").addEventListener("click", function () { setWindow(win - 1, 0.5); });
    $("zoomout").addEventListener("click", function () { setWindow(win + 1, 0.5); });
    setWindow(win, 0.5);
    updateMeasure();
    plotEl.addEventListener("wheel", function (ev) {
      var now = Date.now(), u = ev.deltaMode === 1 ? 16 : ev.deltaMode === 2 ? 400 : 1, d = 0, r, f;
      ev.preventDefault();
      /* Horizontal wheel/trackpad (or Shift+wheel) pans; vertical wheel zooms. */
      if (Math.abs(ev.deltaX) > Math.abs(ev.deltaY)) { d = ev.deltaX; }
      else if (ev.shiftKey) { d = ev.deltaY; }
      if (d !== 0) {
        if (geo) { panBy(d * u / geo.plotW * geo.span); }
        return;
      }
      if (Math.abs(ev.deltaY) < 4 || now - wheelAt < 120) { return; }
      wheelAt = now;
      r = plotEl.getBoundingClientRect();
      f = geo ? Math.max(0, Math.min(1, ((ev.clientX - r.left) * geo.W / r.width - geo.L) / geo.plotW)) : 0.5;
      setWindow(win + (ev.deltaY < 0 ? -1 : 1), f);
    }, { passive: false });
    plotEl.addEventListener("keydown", function (ev) {
      var k = ev.key, span = WINDOWS[win];
      if (k === "ArrowLeft") { panBy(-span / 10); }
      else if (k === "ArrowRight") { panBy(span / 10); }
      else if (k === "Home") { panBy(-1e12); }
      else if (k === "End") { goLive(); }
      else { return; }
      ev.preventDefault();
    });
    $("live").addEventListener("click", goLive);
    $("preset").addEventListener("click", function () {
      sel.forEach(function (ser) { ser.buf = []; });
      origin = nowT();
      live = true;
      meas = null;
      updateMeasure();
      syncLive();
    });
    $("pscroll").addEventListener("input", function () {
      var low = lowEnd();
      live = false;
      viewEnd = low + Number(this.value);
      clampView();
      syncLive();
    });
    $("pscroll").addEventListener("pointerdown", function () { scrolling = true; });
    $("pscroll").addEventListener("pointerup", function () { scrolling = false; requestDraw(); });
    $("pscroll").addEventListener("pointercancel", function () { scrolling = false; });
    /* Drag on the chart to measure: the band keeps plot times. A click without movement clears it. */
    plotEl.addEventListener("pointerdown", function (ev) {
      if (ev.button !== 0 || !geo) { return; }
      drag = { id: ev.pointerId, x: ev.clientX, t: timeAt(ev.clientX), moved: false };
      try { plotEl.setPointerCapture(ev.pointerId); } catch (e) { /* synthetic pointer */ }
    });
    plotEl.addEventListener("pointermove", function (ev) {
      var t;
      if (!drag || ev.pointerId !== drag.id || !geo) { return; }
      if (!drag.moved && Math.abs(ev.clientX - drag.x) < 3) { return; }
      drag.moved = true;
      t = timeAt(ev.clientX);
      meas = { a: Math.min(drag.t, t), b: Math.max(drag.t, t) };
      updateMeasure();
      requestDraw();
    });
    function endDrag(ev) {
      if (!drag || ev.pointerId !== drag.id) { return; }
      if (!drag.moved && meas) { clearMeasure(); }
      drag = null;
    }
    plotEl.addEventListener("pointerup", endDrag);
    plotEl.addEventListener("pointercancel", endDrag);
    document.addEventListener("keydown", function (ev) {
      if (ev.key === "Escape" && meas) { clearMeasure(); }
    });
    document.addEventListener("visibilitychange", requestDraw);
  }

  return { MAX, init, series, find, toggle, addAll, sample, draw: requestDraw, reset, freeze, lanes, areaFor, yrange, laneScale, toCsv, tickLabel, tickMargin };
}(dom, codec, session));
