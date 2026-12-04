/* Add point, under the plot: a table selector and a filter combobox whose popup list holds the
   plottable points of that table not yet plotted; options are ticked, not selected, then added
   together. The points of a table are fetched once per device.
   Exports init(), fill() (rebuild the list), showSpace(space), reset() (device change). */
const plotAdd = (function (dom, api, codec, session, plot) {
  var $ = dom.$, el = dom.el;
  var cache = {}, ticks = {}, active = -1;   /* ticks: address -> ticked */

  function tablePoints(space) {
    var k = session.unit + ":" + space, unit = session.unit;
    if (cache[k]) { return Promise.resolve(cache[k]); }
    return api.all("/api/devices/" + unit + "/points?space=" + space + "&limit=200", "points").then(function (pts) {
      if (unit === session.unit) { cache[k] = pts; }
      return pts;
    });
  }
  function label(space, pt) { return space + " " + pt.address + " · " + pt.type + " · " + pt.kind; }
  function open(on) {
    $("padd_list").hidden = !on;
    $("padd").setAttribute("aria-expanded", String(on));
    if (!on) { active = -1; $("padd").removeAttribute("aria-activedescendant"); }
  }
  function options() { return $("padd_list").querySelectorAll('[role="option"]'); }
  function mark(o) { o.firstChild.textContent = ticks[o.dataset.addr] ? "☑ " : "☐ "; o.setAttribute("aria-selected", String(!!ticks[o.dataset.addr])); }
  function tick(o) { ticks[o.dataset.addr] = !ticks[o.dataset.addr]; mark(o); }
  function activate(i) {
    var os = options();
    if (!os.length) { return; }
    if (active >= 0 && os[active]) { os[active].classList.remove("active"); }
    active = (i + os.length) % os.length;
    os[active].classList.add("active");
    os[active].scrollIntoView({ block: "nearest" });
    $("padd").setAttribute("aria-activedescendant", os[active].id);
  }
  function fill() {
    var space = $("padd_space").value, list = $("padd_list"), unit = session.unit;
    dom.clear(list);
    active = -1;
    $("padd").removeAttribute("aria-activedescendant");
    if (unit === null || !space) { return; }
    tablePoints(space).then(function (pts) {
      var text = $("padd").value.trim().toLowerCase();
      if (unit !== session.unit || space !== $("padd_space").value) { return; }
      dom.clear(list);
      pts.forEach(function (pt) {
        var o, l = label(space, pt);
        if (pt.type === "string" || plot.find(space, pt.address) !== null) { return; }
        if (text !== "" && l.toLowerCase().indexOf(text) < 0) { return; }
        o = el("div", "", "");
        o.id = "padd_o" + pt.address;
        o.setAttribute("role", "option");
        o.dataset.addr = String(pt.address);
        o.appendChild(el("span", ""));
        o.appendChild(el("span", l));
        mark(o);
        list.appendChild(o);
      });
      if (!list.firstChild) { list.appendChild(el("div", "No matching point", "empty")); }
    }).catch(function (e) { dom.say("message", "Cannot list points: " + e.message); });
  }
  function addTicked() {
    var space = $("padd_space").value, list = $("padd_list"), addrs = [], os = options();
    if (session.unit === null) { return; }
    Object.keys(ticks).forEach(function (k) { if (ticks[k]) { addrs.push(k); } });
    if (!addrs.length && os.length === 1) { addrs.push(os[0].dataset.addr); }
    if (!addrs.length) { dom.say("message", "Tick the points to add first", true); return; }
    tablePoints(space).then(function (pts) {
      var skipped;
      ticks = {};
      $("padd").value = "";
      open(false);
      skipped = plot.addAll(space, pts.filter(function (p) { return addrs.indexOf(String(p.address)) >= 0; }));
      dom.say("message", skipped ? "At most " + plot.MAX + " points can be plotted; " + skipped + " not added, remove some first" : "", skipped > 0);
    }).catch(function (e) { dom.say("message", "Cannot list points: " + e.message); });
    list.scrollTop = 0;
  }
  function showSpace(space) {
    $("padd_space").value = space;
    fill();
  }
  function reset() {
    cache = {};
    ticks = {};
  }
  function init() {
    var input = $("padd"), list = $("padd_list");
    codec.SPACES.forEach(function (s) { var o = el("option", s); o.value = s; $("padd_space").appendChild(o); });
    $("padd_space").value = session.space;
    $("padd_space").addEventListener("change", function () { ticks = {}; fill(); });
    $("padd_go").addEventListener("click", addTicked);
    input.addEventListener("focus", function () { open(true); });
    input.addEventListener("click", function () { open(true); });
    input.addEventListener("input", function () { open(true); fill(); });
    list.addEventListener("mousedown", function (ev) { ev.preventDefault(); });
    list.addEventListener("click", function (ev) {
      var o = ev.target.closest ? ev.target.closest('[role="option"]') : null;
      if (o) { tick(o); }
    });
    input.addEventListener("keydown", function (ev) {
      var k = ev.key, os = options();
      if (k === "ArrowDown" || k === "ArrowUp") {
        ev.preventDefault();
        if (list.hidden) { open(true); }
        activate(active < 0 ? (k === "ArrowDown" ? 0 : -1) : active + (k === "ArrowDown" ? 1 : -1));
      } else if (k === "Escape") {
        if (!list.hidden) { ev.stopPropagation(); open(false); }
      } else if (k === "Tab") {
        open(false);
      } else if (k === "Enter") {
        ev.preventDefault();
        if (!list.hidden && active >= 0 && os[active]) { tick(os[active]); } else { addTicked(); }
      } else if (k === " " && active >= 0 && os[active] && input.value === "") {
        ev.preventDefault();
        tick(os[active]);
      }
    });
    document.addEventListener("pointerdown", function (ev) {
      if (!$("pcombo").contains(ev.target)) { open(false); }
    });
  }

  return { init, fill, showSpace, reset };
}(dom, api, codec, session, plot));
