/* Points table: the points of session.space, PAGE per page, with a Plot checkbox per point and the
   values poll.js reads.
   Exports init(hooks), load(), rows(), showValue(row, text, regs), showError(row, message),
   syncChecks(). A row is { pt, v, r }: the point and its value and raw cells.
   hooks: plotted(space, address) -> bool, togglePlot(space, pt, on), pick(address) (an address was
   clicked), refresh() (read the values on screen). */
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
    all = [];
    shown = [];
    cbs = {};
    page = 0;
    dom.clear($("points"));
    return api.all(session.base() + "/points?space=" + session.space + "&limit=200", "points").then(function (pts) {
      if (gen !== session.gen) { return; }
      all = pts;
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
      if (pt.read_only) { ac.appendChild(el("span", "read-only", "chip k-ro")); }
      tr.appendChild(kc);
      tr.appendChild(ac);
      tr.appendChild(v);
      tr.appendChild(el("td", pt.engineering_unit || "", "eu"));
      tr.appendChild(r);
      tr.appendChild(el("td", pt.note || "", "note"));
      body.appendChild(tr);
      return { pt: pt, v: v, r: r };
    });
    $("ptable").classList.toggle("noacc", !all.some(function (pt) { return pt.read_only; }));
    $("ptable").classList.toggle("nounit", !all.some(function (pt) { return pt.engineering_unit; }));
    $("ptable").classList.toggle("nonote", !all.some(function (pt) { return pt.note; }));
    $("range").textContent = all.length ? "points " + (from + 1) + "-" + (from + part.length) + " of " + all.length : "no points in this table";
    $("prev").disabled = page === 0;
    $("next").disabled = from + PAGE >= all.length;
    hooks.refresh();
  }
  /* The rows on screen. */
  function rows() { return shown; }
  function showValue(row, text, regs) {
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

  return { init, load, rows, showValue, showError, syncChecks };
}(dom, api, codec, session));
