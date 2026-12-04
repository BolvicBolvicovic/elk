/* Faults card: the faults set on the device on screen, each with a Clear button, the form that sets
   one, and the Active faults tile of the overview.
   Exports init(), load(), loadIfStale() (load when the list is more than a second old). */
const faults = (function (dom, api, session) {
  const KINDS = ["delay", "drop", "exception", "corrupt", "disconnect", "restart", "sensor-disconnect"];
  var $ = dom.$, el = dom.el, say = dom.say;
  var loadedAt = 0;

  function load() {
    var gen = session.gen;
    loadedAt = Date.now();
    api.call("GET", session.base() + "/faults").then(function (j) {
      var body = $("faults");
      if (gen !== session.gen) { return; }
      dom.clear(body);
      j.faults.forEach(function (f) {
        var tr = el("tr"), d = [], b = el("button", "Clear"), td = el("td");
        if (f.delay_ms !== undefined) { d.push("delay_ms " + f.delay_ms); }
        if (f.code !== undefined) { d.push("code " + f.code); }
        if (f.mode !== undefined) { d.push("mode " + f.mode); }
        if (f.scheduled) { d.push("scheduled"); }
        tr.appendChild(el("td", f.kind));
        tr.appendChild(el("td", f.percent));
        tr.appendChild(el("td", d.join(", ")));
        b.type = "button";
        b.setAttribute("aria-label", "Clear fault " + f.kind);
        b.addEventListener("click", function () {
          api.call("DELETE", session.base() + "/faults/" + f.kind).then(function () { say("ferr", "Cleared " + f.kind, false); load(); })
            .catch(function (e) { say("ferr", e.message); });
        });
        td.appendChild(b);
        tr.appendChild(td);
        body.appendChild(tr);
      });
      $("kpi_faults").textContent = j.faults.length ? String(j.faults.length) : "none";
      $("kpi_faults").className = "v " + (j.faults.length ? "bad" : "ok");
      $("kpi_ftile").classList.toggle("alarm", j.faults.length > 0);
      $("kpi_fsub").textContent = j.faults.map(function (f) { return f.kind; }).join(", ");
      if (!j.faults.length) { var e = el("tr"), c = el("td", "No faults set", "muted"); c.colSpan = 4; e.appendChild(c); body.appendChild(e); }
    }).catch(function (e) { say("ferr", "Cannot list faults: " + e.message); });
  }
  function loadIfStale() { if (Date.now() - loadedAt >= 1000) { load(); } }
  /* Shows the form fields of the chosen kind only. */
  function fields() {
    var k = $("fkind").value;
    $("fdelay_l").hidden = k !== "delay";
    $("fcode_l").hidden = k !== "exception";
    $("fmode_l").hidden = k !== "corrupt";
  }
  function init() {
    KINDS.forEach(function (k) { $("fkind").appendChild(el("option", k)); });
    fields();
    $("fkind").addEventListener("change", fields);
    $("fset").addEventListener("click", function () {
      var k = $("fkind").value, b = { percent: dom.number("fpercent") };
      if (k === "delay") { b.delay_ms = dom.number("fdelay"); }
      if (k === "exception") { b.code = dom.number("fcode"); }
      if (k === "corrupt") { b.mode = $("fmode").value; }
      if (Object.keys(b).some(function (n) { return n !== "mode" && isNaN(b[n]); })) { say("ferr", "Fields must be numbers"); return; }
      api.call("PUT", session.base() + "/faults/" + k, b).then(function () { say("ferr", "Set " + k, false); load(); })
        .catch(function (e) { say("ferr", e.message); });
    });
  }

  return { init, load, loadIfStale };
}(dom, api, session));
