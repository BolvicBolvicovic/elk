/* Write card: sets the decoded value of a point, or writes raw registers (or bits) from an address,
   in the table on screen, and slides the value of a numeric point with a slider.
   Exports init(hooks), pick(address) (fill the address in and go to the value), reset() (hide the slider,
   when the device or table changes), bounds(pt) and throttled(send, gap, clock) (pure, for the tests).
   hooks: refresh() (read the values again after a write), pinned(address, on) (the point at address was
   pinned or released), point(address) (the point of the table on screen that starts there, or null).
   The slider writes through PUT .../value like Set value, at most one request in flight and one every
   100 ms, keeping only the latest position, so it leaves the endpoint's few connections to the poller. */
const writer = (function (dom, api, session) {
  var $ = dom.$, say = dom.say, hooks = null, GAP = 100;
  var slide = null, current = null;   /* slide: the throttled writer of the slider; current: the point it is on */

  /* The slider range of a point: its (range ...) when it has one, else its type's limits; a type too wide
     for a slider (32 and 64 bits, floats) gets a span the user can change, and editable is true. */
  function bounds(pt) {
    var t = pt.type;
    if (typeof pt.min === "number" && typeof pt.max === "number" && pt.min < pt.max) {
      return { min: pt.min, max: pt.max, step: t === "float32" || t === "float64" ? (pt.max - pt.min) / 1000 : 1, editable: false };
    }
    switch (t) {
      case "bit": return { min: 0, max: 1, step: 1, editable: false };
      case "u16": return { min: 0, max: 65535, step: 1, editable: false };
      case "s16": return { min: -32768, max: 32767, step: 1, editable: false };
      case "u32": case "u64": return { min: 0, max: 1000, step: 1, editable: true };
      case "s32": case "s64": return { min: -1000, max: 1000, step: 1, editable: true };
      case "float32": case "float64": return { min: 0, max: 100, step: 0.1, editable: true };
    }
    return null;
  }
  /* send(v) -> promise, called with the latest pushed value: at most one call is running, and calls are at
     least `gap` ms apart; values pushed meanwhile are dropped except the last. clock = { now(), setTimeout(fn, ms) }. */
  function throttled(send, gap, clock) {
    var latest = 0, has = false, busy = false, last = -Infinity, timer = false;
    function go() {
      var wait = last + gap - clock.now(), v;
      if (!has || busy) { return; }
      if (wait > 0) {
        if (!timer) { timer = true; clock.setTimeout(function () { timer = false; go(); }, wait); }
        return;
      }
      v = latest;
      has = false;
      busy = true;
      last = clock.now();
      function done() { busy = false; go(); }
      Promise.resolve(send(v)).then(done, done);
    }
    return { push: function (v) { latest = v; has = true; go(); }, cancel: function () { has = false; } };
  }
  function address() {
    var a = dom.number("addr");
    if (!(a >= 0 && a <= 65535 && a === Math.floor(a))) { say("werr", "Address must be a number from 0 to 65535"); return null; }
    return a;
  }
  function send(method, path, body, ok, pinned) {
    api.call(method, path, body).then(function () { say("werr", ok, false); if (pinned !== undefined) { hooks.pinned(pinned, true); } hooks.refresh(); })
      .catch(function (e) { say("werr", e.message); });
  }
  function pick(a) {
    $("addr").value = a;
    $("val").focus();
    follow();
  }
  /* Puts the slider on the point at the address typed (a numeric point of the table on screen), or hides it. */
  function follow() {
    var a = dom.number("addr"), pt = a >= 0 && a === Math.floor(a) ? hooks.point(a) : null, b = pt ? bounds(pt) : null;
    reset();
    if (!pt || !b) { return; }
    current = pt;
    $("slide_row").hidden = false;
    $("span_row").hidden = !b.editable;
    $("smin").value = b.min;
    $("smax").value = b.max;
    range();
    var cur = dom.number("val");
    $("slide").value = isNaN(cur) ? $("slide").min : Math.max(Number($("slide").min), Math.min(Number($("slide").max), cur));
    $("slide_val").textContent = "";
  }
  /* The slider's own range, from the span boxes (or the point's bounds). */
  function range() {
    var b = bounds(current), lo = dom.number("smin"), hi = dom.number("smax");
    if (!b.editable || !(lo < hi)) { lo = b.min; hi = b.max; }
    $("slide").min = lo;
    $("slide").max = hi;
    $("slide").step = b.step;
  }
  /* Hides the slider and drops the values it still had to send (the device or the table changed). */
  function reset() {
    if (slide) { slide.cancel(); }
    current = null;
    $("slide_row").hidden = true;
    $("span_row").hidden = true;
  }
  function init(h) {
    hooks = h;
    slide = throttled(function (v) {
      var a = Number(current.address);
      return api.call("PUT", session.base() + "/" + session.space + "/" + a + "/value", { value: v }).then(function () {
        say("werr", "", false);
        hooks.pinned(a, true);
      }).catch(function (e) { say("werr", e.message); });
    }, GAP, { now: Date.now, setTimeout: function (fn, ms) { return setTimeout(fn, ms); } });
    $("addr").addEventListener("change", follow);
    $("slide").addEventListener("input", function () {
      if (!current) { return; }
      $("slide_val").textContent = $("slide").value;
      $("val").value = $("slide").value;
      slide.push(Number($("slide").value));
    });
    $("smin").addEventListener("change", range);
    $("smax").addEventListener("change", range);
    $("slide_rel").addEventListener("click", function () {
      if (!current) { return; }
      var a = current.address;
      slide.cancel();
      api.call("DELETE", session.base() + "/" + session.space + "/" + a + "/value").then(function () {
        say("werr", "Released " + a, false);
        hooks.pinned(a, false);
        hooks.refresh();
      }).catch(function (e) { say("werr", e.message); });
    });
    $("setval").addEventListener("click", function () {
      var a = address(), v = dom.number("val");
      if (a === null) { return; }
      if (isNaN(v)) { say("werr", "Value must be a number"); return; }
      send("PUT", session.base() + "/" + session.space + "/" + a + "/value", { value: v }, "Value set at " + a, a);
    });
    $("setraw").addEventListener("click", function () {
      var a = address(), vals;
      if (a === null) { return; }
      vals = $("raw").value.split(/[\s,]+/).filter(Boolean).map(Number);
      if (!vals.length || vals.some(function (n) { return !isFinite(n); })) { say("werr", "Raw values must be a list of numbers"); return; }
      send("PUT", session.base() + "/" + session.space + "/" + a, { values: vals }, "Wrote " + vals.length + " value" + (vals.length === 1 ? "" : "s") + " at " + a);
    });
  }

  return { init, pick, reset, bounds, throttled };
}(dom, api, session));
