/* Write card: sets the decoded value of a point, or writes raw registers (or bits) from an address,
   in the table on screen, and slides the value of a numeric point with a slider.
   Exports init(hooks), pick(address) (fill the address in and go to the value), reset() (hide the slider and
   stop a preset, when the device or table changes), bounds(pt), throttled(send, gap, clock), shape(...) and
   preset(...) (pure or clock-driven, for the tests).
   A preset (step, ramp or sine, amplitude, period, duration in seconds) moves the slider around the value it
   is on and feeds the same throttled writer, so it is page-side: unlike a point's (ramp ...) the device does
   not run it, and it stops when the page leaves the device. Values stay inside the slider's range.
   hooks: refresh() (read the values again after a write), pinned(address, on) (the point at address was
   pinned or released), point(address) (the point of the table on screen that starts there, or null), value(address) (the number
   shown for it, or null; optional).
   The slider writes through PUT .../value like Set value, at most one request in flight and one every
   100 ms, keeping only the latest position, so it leaves the endpoint's few connections to the poller. */
const writer = (function (dom, api, session) {
  var $ = dom.$, say = dom.say, hooks = null, GAP = 100;
  var slide = null, current = null, playing = null;   /* slide: the throttled writer of the slider; current: the point it is on */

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
  /* The value of a preset shape `t` seconds in, around `centre` with half-height `amp`: "step" is a square wave
     (centre + amp for half a period, then centre - amp), "ramp" a rising sawtooth from centre - amp to
     centre + amp every period, "sine" centre + amp * sin. The result is held inside [min, max]. */
  function shape(kind, centre, amp, period, t, min, max) {
    var ph = period > 0 ? (t / period) % 1 : 0, v;
    switch (kind) {
      case "step": v = centre + (ph < 0.5 ? amp : -amp); break;
      case "ramp": v = centre - amp + 2 * amp * ph; break;
      default: v = centre + amp * Math.sin(2 * Math.PI * ph);
    }
    return Math.max(min, Math.min(max, v));
  }
  /* Plays a preset: every GAP ms it pushes shape(...) for the time since the start, until duration seconds
     passed (0: until stopped) or stop() is called; done() runs once at the end. clock as for throttled(). */
  function preset(p, push, clock, done) {
    var t0 = clock.now(), stopped = false;
    function tick() {
      var t = (clock.now() - t0) / 1000;
      if (stopped) { return; }
      if (p.duration > 0 && t > p.duration) { stopped = true; done(); return; }
      push(shape(p.kind, p.centre, p.amp, p.period, t, p.min, p.max));
      clock.setTimeout(tick, GAP);
    }
    tick();
    return { stop: function () { if (!stopped) { stopped = true; done(); } } };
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
    $("pre_row").hidden = false;
    $("span_row").hidden = !b.editable;
    $("smin").value = b.min;
    $("smax").value = b.max;
    range();
    var cur = hooks.value ? hooks.value(pt.address) : null;
    if (cur === null) { cur = dom.number("val"); }
    else { $("val").value = cur; }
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
    if (playing) { playing.stop(); }
    if (slide) { slide.cancel(); }
    current = null;
    $("slide_row").hidden = true;
    $("pre_row").hidden = true;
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
    $("pre_go").addEventListener("click", function () {
      var kind = $("pre_kind").value, amp = dom.number("pre_amp"), period = dom.number("pre_period"), dur = dom.number("pre_dur");
      if (playing) { playing.stop(); return; }
      if (!current) { return; }
      if (isNaN(amp) || !(period > 0) || isNaN(dur) || dur < 0) { say("werr", "Amplitude, period and duration must be numbers (the period above 0)"); return; }
      say("werr", "", false);
      $("pre_go").textContent = "Stop";
      playing = preset({ kind: kind, centre: Number($("slide").value), amp: amp, period: period, duration: dur,
        min: Number($("slide").min), max: Number($("slide").max) }, function (v) {
        $("slide").value = v;
        $("slide_val").textContent = $("slide").value;
        $("val").value = $("slide").value;
        slide.push(Number($("slide").value));
      }, { now: Date.now, setTimeout: function (fn, ms) { return setTimeout(fn, ms); } }, function () {
        playing = null;
        $("pre_go").textContent = "Play";
      });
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

  return { init, pick, reset, bounds, throttled, shape, preset };
}(dom, api, session));
