/* Points table: the points of session.space, PAGE per page, with a Plot checkbox per point and the
   values poll.js reads.
   Exports init(hooks), load(), rows(), showValue(row, text, regs), showError(row, message),
   syncChecks(), setPinned(address, on), point(address), value(address). A row is { pt, v, r, text, pin, rel }: the point, its value and raw
   cells, the last value shown as text and the Pin and Release buttons.
   hooks: plotted(space, address) -> bool, togglePlot(space, pt, on), pick(address) (an address was
   clicked), refresh() (read the values on screen), loading() (the table is about to be listed again) and
   listed(points) (it was); both optional.
   A point that is pinned (the host set its value: it stays until released) shows a pinned chip; Pin sets
   the point to the value on screen, Release gives it back to the device. */
const table = (function (dom, api, codec, session) {
  const PAGE = 50;
  var $ = dom.$, el = dom.el;
  var hooks = null, all = [], page = 0, shown = [], cbs = {};   /* cbs: address -> checkbox on screen */

  function init(h) {
    hooks = h;
    $("prev").addEventListener("click", function () { page--; render(); });
    $("next").addEventListener("click", function () { page++; render(); });
  }
  /* Lists the points of the table on screen again, from the first page. */
  function load() {
    var gen = ++session.gen;
    if (hooks.loading) { hooks.loading(); }
    all = [];
    shown = [];
    cbs = {};
    page = 0;
    dom.clear($("points"));
    return api.all(session.base() + "/points?space=" + session.space + "&limit=200", "points").then(function (pts) {
      if (gen !== session.gen) { return; }
      all = pts;
      if (hooks.listed) { hooks.listed(pts); }
      render();
    }).catch(function (e) { dom.say("message", "Cannot list points: " + e.message); });
  }
  function render() {
    var body = $("points"), from = page * PAGE, part = all.slice(from, from + PAGE);
    dom.clear(body);
    cbs = {};
    shown = part.map(function (pt) {
      var tr = el("tr"), pc = el("td"), a = el("td"), b = el("button", pt.address, "link"), v = el("td", "", "num"), r = el("td", "", "raw");
      b.type = "button";
      b.addEventListener("click", function () { hooks.pick(pt.address); });
      if (pt.type !== "string") {
        var cb = document.createElement("input");
        cb.type = "checkbox";
        cb.style.width = "auto";
        cb.checked = hooks.plotted(session.space, pt.address);
        cb.setAttribute("aria-label", "Plot " + session.space + " " + pt.address);
        cb.addEventListener("change", function () { hooks.togglePlot(session.space, pt, cb.checked); });
        pc.appendChild(cb);
        cbs[pt.address] = cb;
      }
      tr.appendChild(pc);
      a.appendChild(b);
      tr.appendChild(a);
      tr.appendChild(el("td", pt.type + (pt.type === "string" ? "[" + pt.registers + "]" : "")));
      var kc = el("td"), ac = el("td", "", "acc");
      kc.appendChild(el("span", pt.kind, "chip k-" + pt.kind));
      var pinned = el("span", "pinned", "chip k-pin"), pc2 = el("td", "", "pin"), pin = el("button", "Pin"), rel = el("button", "Release");
      kc.appendChild(pinned);
      if (pt.read_only) { ac.appendChild(el("span", "read-only", "chip k-ro")); }
      tr.appendChild(kc);
      tr.appendChild(ac);
      tr.appendChild(v);
      tr.appendChild(el("td", pt.unit || "", "eu"));
      tr.appendChild(r);
      tr.appendChild(el("td", pt.note || "", "note"));
      pin.type = rel.type = "button";
      pin.title = "Hold the point at the value shown: it stays until released";
      rel.title = "Give the point back to the device";
      pin.setAttribute("aria-label", "Pin " + session.space + " " + pt.address);
      rel.setAttribute("aria-label", "Release " + session.space + " " + pt.address);
      var row = { pt: pt, v: v, r: r, text: null, pin: pin, rel: rel, chip: pinned };
      pin.addEventListener("click", function () { send(row, "PUT"); });
      rel.addEventListener("click", function () { send(row, "DELETE"); });
      if (pt.type !== "string") { pc2.appendChild(pin); pc2.appendChild(rel); }
      tr.appendChild(pc2);
      body.appendChild(tr);
      showPinned(row);
      return row;
    });
    $("ptable").classList.toggle("noacc", !all.some(function (pt) { return pt.read_only; }));
    $("ptable").classList.toggle("nounit", !all.some(function (pt) { return pt.unit; }));
    $("ptable").classList.toggle("nonote", !all.some(function (pt) { return pt.note; }));
    $("range").textContent = all.length ? "points " + (from + 1) + "-" + (from + part.length) + " of " + all.length : "no points in this table";
    $("prev").disabled = page === 0;
    $("next").disabled = from + PAGE >= all.length;
    hooks.refresh();
  }
  /* The Pin and Release buttons and the chip of a row follow pt.pinned. */
  function showPinned(row) {
    row.chip.hidden = !row.pt.pinned;
    row.pin.disabled = !!row.pt.pinned;
    row.rel.disabled = !row.pt.pinned;
  }
  /* Pin sets the point to the value on screen, Release undoes it; a refusal (a machine drives the point, a
     value outside its range) is shown above the table. */
  function send(row, method) {
    var v = Number(row.text), path = session.base() + "/" + session.space + "/" + row.pt.address + "/value";
    if (method === "PUT" && (row.text === null || isNaN(v))) { dom.say("message", "No value to pin yet"); return; }
    api.call(method, path, method === "PUT" ? { value: v } : undefined).then(function () {
      dom.say("message", "", false);
      row.pt.pinned = method === "PUT";
      showPinned(row);
      hooks.refresh();
    }).catch(function (e) { dom.say("message", (method === "PUT" ? "Cannot pin " : "Cannot release ") + session.space + " " + row.pt.address + ": " + e.message); });
  }
  /* A write made elsewhere (the write form) pins the point at address. */
  function setPinned(address, on) {
    shown.forEach(function (row) { if (row.pt.address === address) { row.pt.pinned = on; showPinned(row); } });
  }
  /* The point of the table on screen that starts at address, or null. */
  function point(address) {
    for (var i = 0; i < all.length; i++) { if (all[i].address === address) { return all[i]; } }
    return null;
  }
  /* The value on screen of the point that starts at address, as a number, or null before it was read. */
  function value(address) {
    for (var i = 0; i < shown.length; i++) {
      if (shown[i].pt.address === address && shown[i].text !== null && !isNaN(Number(shown[i].text))) { return Number(shown[i].text); }
    }
    return null;
  }
  /* The rows on screen. */
  function rows() { return shown; }
  function showValue(row, text, regs) {
    row.text = text;
    row.v.className = "num";
    if (codec.isBit(session.space)) {
      dom.clear(row.v);
      row.v.appendChild(el("span", text === "1" ? "ON" : "OFF", "pill " + (text === "1" ? "on" : "off")));
    } else { row.v.textContent = text; }
    row.r.textContent = regs.join(" ");
  }
  function showError(row, message) {
    row.v.textContent = message;
    row.v.className = "err";
    row.r.textContent = "";
  }
  /* Ticks the Plot checkboxes of the plotted points again, after the plot selection changed. */
  function syncChecks() {
    shown.forEach(function (row) {
      if (cbs[row.pt.address]) { cbs[row.pt.address].checked = hooks.plotted(session.space, row.pt.address); }
    });
  }

  return { init, load, rows, showValue, showError, syncChecks, setPinned, point, value };
}(dom, api, codec, session));
