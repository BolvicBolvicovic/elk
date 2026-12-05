/* Polling: reads the points on screen and the plotted ones every period of the Refresh every
   selector (remembered by the browser), and shows the achieved rate in the header.
   Exports init(), start() (start the timer, once a device is shown), refresh() (read now; a call
   while a read is running is skipped), clearRate(). */
const poll = (function (dom, api, codec, session, table, plot, faults) {
  const EVERY = [10, 20, 50, 100, 250, 500, 1000, 2000, 5000, 10000];
  var $ = dom.$;
  var every = 1000, timer = null, busy = false, ticks = [], rateAt = 0;

  /* The table rows and the plotted series, read together: contiguous points of a table become one
     raw read (<= 125 registers, <= 2000 bits). A point that is both is read once. */
  function refresh() {
    var runs = [], gen = session.gen, items = {}, bySpace = {};
    if (busy) { return; }
    table.rows().forEach(function (row) {
      items[session.space + ":" + row.pt.address] = { space: session.space, pt: row.pt, row: row, ser: null };
    });
    plot.series().forEach(function (ser) {
      var k = ser.space + ":" + ser.pt.address;
      if (!items[k]) { items[k] = { space: ser.space, pt: ser.pt, row: null, ser: null }; }
      items[k].ser = ser;
    });
    Object.keys(items).forEach(function (k) {
      var it = items[k];
      (bySpace[it.space] = bySpace[it.space] || []).push(it);
    });
    Object.keys(bySpace).forEach(function (space) {
      var limit = codec.isBit(space) ? 2000 : 125, cur = null;
      bySpace[space].sort(function (x, y) { return x.pt.address - y.pt.address; });
      bySpace[space].forEach(function (it) {
        var end = it.pt.address + it.pt.registers;
        if (cur && cur.end === it.pt.address && end - cur.start <= limit) { cur.items.push(it); cur.end = end; }
        else { cur = { space: space, start: it.pt.address, end: end, items: [it] }; runs.push(cur); }
      });
    });
    busy = true;
    Promise.all(runs.map(function (run) {
      return api.call("GET", session.base() + "/" + run.space + "/" + run.start + "?count=" + (run.end - run.start)).then(function (j) {
        var t = Date.now();
        if (gen !== session.gen) { return; }
        run.items.forEach(function (it) {
          var regs = j.values.slice(it.pt.address - run.start, it.pt.address - run.start + it.pt.registers);
          var text = codec.decode(it.pt, regs), v = Number(text);
          if (it.row) { table.showValue(it.row, text, regs); }
          if (it.ser) { plot.sample(it.ser, t, isFinite(v) ? v : null, text); }
        });
      }).catch(function (e) {
        var t = Date.now();
        if (gen !== session.gen) { return; }
        run.items.forEach(function (it) {
          if (it.row) { table.showError(it.row, e.message); }
          if (it.ser) { plot.sample(it.ser, t, null, "error"); }
        });
      });
    })).then(function () { busy = false; ticked(); plot.draw(); }, function () { busy = false; });
    faults.loadIfStale();
  }
  /* Achieved rate: completed reads of the last second, shown a few times a second. */
  function ticked() {
    var t = Date.now(), txt;
    ticks.push(t);
    while (ticks[0] < t - 1000) { ticks.shift(); }
    if (t - rateAt >= 250) {
      rateAt = t;
      txt = ticks.length + (ticks.length === 1 ? " sample/s" : " samples/s");
      $("rate").textContent = "≈ " + txt;
    }
  }
  function clearRate() {
    ticks = [];
    $("rate").textContent = "";
  }
  function start() {
    if (timer !== null) { clearInterval(timer); }
    timer = setInterval(function () { if (session.page === "device" && !session.paused && !document.hidden && session.unit !== null) { refresh(); } }, every);
  }
  function init() {
    var sel = $("every"), saved = null;
    try { saved = Number(localStorage.getItem("mogbus.every")); } catch (e) { saved = null; }
    if (EVERY.indexOf(saved) >= 0) { every = saved; }
    EVERY.forEach(function (ms) {
      var o = dom.el("option", ms < 1000 ? ms + " ms" : ms / 1000 + " s");
      o.value = ms;
      o.selected = ms === every;
      sel.appendChild(o);
    });
    sel.addEventListener("change", function () {
      every = Number(sel.value);
      try { localStorage.setItem("mogbus.every", String(every)); } catch (e) { /* storage unavailable */ }
      if (session.unit !== null) { start(); }
    });
  }

  return { init, start, refresh, clearRate };
}(dom, api, codec, session, table, plot, faults));
