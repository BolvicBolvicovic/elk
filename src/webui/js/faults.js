/* Faults card: the faults set on the device on screen, each with a Clear button, the form that sets
   one, and the Active faults tile of the overview.
   Exports init(), load(), loadIfStale() (load when the list is more than a second old). */
const faults = (function (dom, api, session) {
  const KINDS = ["delay", "drop", "error", "corrupt", "disconnect", "restart", "sensor-disconnect"];
  var $ = dom.$, el = dom.el, say = dom.say;
  var loadedAt = 0;

  /* One table row with a Clear button that sends DELETE to path. */
  function row(cells, label, path, what) {
    var tr = el("tr"), b = el("button", "Clear"), td = el("td");
    cells.forEach(function (c) { tr.appendChild(el("td", c)); });
    b.type = "button";
    b.setAttribute("aria-label", "Clear fault " + label);
    b.addEventListener("click", function () {
      api.call("DELETE", session.base() + path).then(function () { say("ferr", "Cleared " + what, false); load(); })
        .catch(function (e) { say("ferr", e.message); });
    });
    td.appendChild(b);
    tr.appendChild(td);
    return tr;
  }
  /* A custom fault (made in the config or the library, never here): name, target, trigger, filters. */
  function customRow(c) {
    var t = c.target.kind === "point" ? c.target.space + " " + c.target.address : "device";
    var trig = c.trigger === "every" ? c.fire + " of every " + c.every :
      c.trigger === "schedule" ? "schedule (" + c.schedule.length + " steps)" : c.percent + "%";
    var d = [];
    if (c.function_codes && c.function_codes.length) { d.push("fc " + c.function_codes.join(",")); }
    if (c.address_first !== undefined) { d.push("addr " + c.address_first + "-" + c.address_last); }
    return row(["custom", c.name + " on " + t, trig + (d.length ? ", " + d.join(", ") : "")],
      "custom " + c.name, "/faults/custom/" + encodeURIComponent(c.name), c.name);
  }

  function load() {
    var gen = session.gen;
    loadedAt = Date.now();
    api.call("GET", session.base() + "/faults").then(function (j) {
      var body = $("faults");
      if (gen !== session.gen) { return; }
      dom.clear(body);
      var custom = j.custom || [], n = j.faults.length + custom.length;
      j.faults.forEach(function (f) {
        var d = [];
        if (f.delay_ms !== undefined) { d.push("delay_ms " + f.delay_ms); }
        if (f.code) { d.push("code " + f.code); }
        if (f.mode !== undefined) { d.push("mode " + f.mode); }
        if (f.scheduled) { d.push("scheduled"); }
        body.appendChild(row([f.kind, f.percent, d.join(", ")], f.kind, "/faults/" + f.kind, f.kind));
      });
      custom.forEach(function (c) { body.appendChild(customRow(c)); });
      $("kpi_faults").textContent = n ? String(n) : "none";
      $("kpi_faults").className = "v " + (n ? "bad" : "ok");
      $("kpi_ftile").classList.toggle("alarm", n > 0);
      $("kpi_fsub").textContent = j.faults.map(function (f) { return f.kind; })
        .concat(custom.map(function (c) { return c.name; })).join(", ");
      if (!n) { var e = el("tr"), c = el("td", "No faults set", "muted"); c.colSpan = 4; e.appendChild(c); body.appendChild(e); }
    }).catch(function (e) { say("ferr", "Cannot list faults: " + e.message); });
  }
  function loadIfStale() { if (Date.now() - loadedAt >= 1000) { load(); } }
  /* Shows the form fields of the chosen kind only. */
  function fields() {
    var k = $("fkind").value;
    $("fdelay_l").hidden = k !== "delay";
    $("fcode_l").hidden = k !== "error";
    $("fmode_l").hidden = k !== "corrupt";
  }
  function init() {
    KINDS.forEach(function (k) { $("fkind").appendChild(el("option", k)); });
    fields();
    $("fkind").addEventListener("change", fields);
    $("fset").addEventListener("click", function () {
      var k = $("fkind").value, b = { percent: dom.number("fpercent") };
      if (k === "delay") { b.delay_ms = dom.number("fdelay"); }
      if (k === "error" && $("fcode").value.trim() !== "") { b.code = dom.number("fcode"); }
      if (k === "corrupt") { b.mode = $("fmode").value; }
      if (Object.keys(b).some(function (n) { return n !== "mode" && isNaN(b[n]); })) { say("ferr", "Fields must be numbers"); return; }
      api.call("PUT", session.base() + "/faults/" + k, b).then(function () { say("ferr", "Set " + k, false); load(); })
        .catch(function (e) { say("ferr", e.message); });
    });
  }

  return { init, load, loadIfStale };
}(dom, api, session));
