/* Write card: sets the decoded value of a point, or writes raw registers (or bits) from an address, in the
   table on screen. The slider and the presets of the same card are slider.js.
   Exports init(hooks), pick(address) (fill the address in and go to the value).
   hooks: refresh() (read the values again after a write), pinned(address, on) (the point at address was
   pinned: Set value pins it), follow() (the address changed: the slider looks at it). */
const writer = (function (dom, api, session) {
  var $ = dom.$, say = dom.say, hooks = null;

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
    hooks.follow();
  }
  function init(h) {
    hooks = h;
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

  return { init, pick };
}(dom, api, session));
