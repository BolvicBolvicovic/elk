/* Wiring: connects the modules through their hooks, owns the header controls (device selector, Pause,
   Refresh now), the table and view tabs and the device tiles, then loads the device list. Exports
   nothing. */
(function (dom, api, codec, session, table, plot, plotAdd, faults, actions, writer, overview, poll) {
  var $ = dom.$, el = dom.el, devices = [];

  /* The Device and Points per table tiles. */
  function showDevice() {
    var d = devices.filter(function (x) { return String(x.unit) === String(session.unit); })[0];
    if (!d) { return; }
    $("kpi_dev").textContent = d.name;
    $("kpi_dev_sub").textContent = "unit " + d.unit + (devices.length > 1 ? " (" + devices.length + " devices)" : "");
    codec.SPACES.forEach(function (sp) { $("kpi_p_" + sp).textContent = d.points ? String(d.points[sp]) : "-"; });
  }
  /* One segmented tab per name in host; pick(name) runs on a click. */
  function tabs(host, names, current, pick) {
    names.forEach(function (name) {
      var b = el("button", name);
      b.type = "button";
      b.setAttribute("role", "tab");
      b.setAttribute("aria-selected", String(name === current));
      b.addEventListener("click", function () {
        Array.prototype.forEach.call(host.children, function (c) { c.setAttribute("aria-selected", String(c === b)); });
        pick(name);
      });
      host.appendChild(b);
    });
  }

  table.init({
    plotted: function (space, address) { return plot.find(space, address) !== null; },
    togglePlot: plot.toggle,
    pick: writer.pick,
    refresh: poll.refresh,
  });
  plot.init({
    refresh: poll.refresh,
    changed: function () { table.syncChecks(); plotAdd.fill(); },
  });
  plotAdd.init();
  faults.init();
  writer.init({ refresh: poll.refresh });
  overview.init({
    select: function (unit) {
      $("device").value = String(unit);
      $("device").dispatchEvent(new Event("change"));
    },
  });
  poll.init();

  $("pause").addEventListener("click", function () {
    session.paused = !session.paused;
    this.textContent = session.paused ? "Resume" : "Pause";
    this.setAttribute("aria-pressed", String(session.paused));
    poll.clearRate();
    plot.freeze();
  });
  $("refresh").addEventListener("click", poll.refresh);
  $("device").addEventListener("change", function () {
    session.unit = this.value;
    showDevice();
    plot.reset();
    plotAdd.reset();
    table.load();
    faults.load();
    actions.load();
    plotAdd.fill();
    overview.load();
  });
  tabs($("tabs"), codec.SPACES, session.space, function (space) {
    session.space = space;
    plotAdd.showSpace(space);
    table.load();
  });
  tabs($("views"), ["Table", "Plot"], "Table", function (name) {
    session.view = name.toLowerCase();
    $("tableview").hidden = session.view !== "table";
    $("plotview").hidden = session.view !== "plot";
    plot.draw();
  });

  api.call("GET", "/api/devices").then(function (list) {
    var sel = $("device");
    list.forEach(function (d) {
      var o = el("option", "unit " + d.unit + " - " + d.name);
      o.value = d.unit;
      sel.appendChild(o);
    });
    devices = list;
    session.unit = list.length ? list[0].unit : null;
    overview.load();
    if (!list.length) { return; }
    showDevice();
    table.load();
    actions.load();
    plotAdd.fill();
    poll.start();
  }).catch(function (e) { dom.say("message", "Cannot read /api/devices: " + e.message); });
}(dom, api, codec, session, table, plot, plotAdd, faults, actions, writer, overview, poll));
