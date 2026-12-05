/* Faults card: the faults set on the device on screen, each with a Clear button, the form that sets
   one, and the Active faults tile of the overview.
   Exports init(), load(), loadIfStale() (load when the list is more than a second old). */
const faults = (function (dom, api, session) {
  const KINDS = ["delay", "drop", "exception", "corrupt", "disconnect", "restart", "sensor-disconnect", "custom"];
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
  function customRow(c) {
    var d = [c.name];
    if (c.function_codes && c.function_codes.length) { d.push("fc " + c.function_codes.join(",")); }
    if (c.address_first !== undefined) { d.push("addr " + c.address_first + "-" + c.address_last); }
    d.push(c.effects);
    if (c.scheduled) { d.push("scheduled"); }
    return row(["custom", c.every ? "every " + c.every + " fire " + c.fire : c.percent, d.join(", ")],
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
        if (f.code !== undefined) { d.push("code " + f.code); }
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
    $("fcode_l").hidden = k !== "exception";
    $("fmode_l").hidden = k !== "corrupt";
    var c = k === "custom", every = c && $("ftrig").value === "every";
    ["fname_l", "ftrig_l", "ffcs_l", "faddr_l", "feffects_l"].forEach(function (id) { $(id).hidden = !c; });
    $("fevery_l").hidden = !every;
    $("fpercent_l").hidden = every;
  }
  /* PUTs the custom fault of the form: trigger by percent or every/fire, optional codes and range. */
  function setCustom() {
    var name = $("fname").value.trim(), b = { effects: $("feffects").value.trim() };
    var fcs = $("ffcs").value.trim(), first = $("faddr1").value.trim(), last = $("faddr2").value.trim();
    if ($("ftrig").value === "every") { b.every = dom.number("fevery"); b.fire = dom.number("ffire"); }
    else { b.percent = dom.number("fpercent"); }
    if (fcs) { b.function_codes = fcs.split(/[\s,]+/).map(Number); }
    if (first || last) { b.address_first = dom.number("faddr1"); b.address_last = dom.number("faddr2"); }
    if (!name) { say("ferr", "A custom fault needs a name"); return; }
    if (!b.effects) { say("ferr", "A custom fault needs effects"); return; }
    if (Object.keys(b).some(function (n) { return n !== "effects" && n !== "function_codes" && isNaN(b[n]); }) ||
        (b.function_codes && b.function_codes.some(isNaN))) { say("ferr", "Fields must be numbers"); return; }
    api.call("PUT", session.base() + "/faults/custom/" + encodeURIComponent(name), b)
      .then(function () { say("ferr", "Set " + name, false); load(); })
      .catch(function (e) { say("ferr", e.message); });
  }
  function init() {
    KINDS.forEach(function (k) { $("fkind").appendChild(el("option", k)); });
    fields();
    $("fkind").addEventListener("change", fields);
    $("ftrig").addEventListener("change", fields);
    $("fset").addEventListener("click", function () {
      var k = $("fkind").value, b = { percent: dom.number("fpercent") };
      if (k === "custom") { setCustom(); return; }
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
