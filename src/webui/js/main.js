/* Wiring: connects the modules through their hooks, owns the pages (the overview on an empty hash,
   a device on #device/UNIT, so the back button and links work), the header controls (page selector,
   Pause, Refresh now), the table and view tabs and the device tiles, then loads the device list.
   Exports nothing. */
(function (dom, api, codec, session, table, plot, plotAdd, faults, actions, writer, slider, manage, overview, endpointFaults, poll) {
  var $ = dom.$, el = dom.el, devices = [];

  /* The Device and Points per table tiles. */
  function showDevice() {
    var d = devices.filter(function (x) { return String(x.unit) === String(session.unit); })[0];
    if (!d) {
      $("kpi_dev").textContent = "unit " + session.unit;
      $("kpi_dev_sub").textContent = "no endpoint serves it yet";
      codec.SPACES.forEach(function (sp) { $("kpi_p_" + sp).textContent = "-"; });
      return;
    }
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
    loading: slider.reset,
    listed: function (pts) { manage.names(pts.map(function (p) { return p.name; })); },
  });
  plot.init({
    refresh: poll.refresh,
    changed: function () { table.syncChecks(); plotAdd.fill(); },
  });
  plotAdd.init();
  faults.init();
  slider.init({ pinned: table.setPinned, point: table.point, value: table.value });
  writer.init({ refresh: poll.refresh, pinned: table.setPinned, follow: slider.follow });
  manage.init({ open: function (unit) { location.hash = "#device/" + unit; }, changed: function () { loadDevices(); if (session.page === "overview") { overview.load(); } else { table.load(); } } });
  overview.init({ select: function (unit) { location.hash = "#device/" + unit; } });
  poll.init();

  $("pause").addEventListener("click", function () {
    session.paused = !session.paused;
    this.textContent = session.paused ? "Resume" : "Pause";
    this.setAttribute("aria-pressed", String(session.paused));
    poll.clearRate();
    plot.freeze();
  });
  $("refresh").addEventListener("click", poll.refresh);
  /* Shows the page the hash names; an unknown device falls back to the overview. */
  function route() {
    var m = /^#device\/(\d+)$/.exec(location.hash);
    var unit = m && (devices.some(function (d) { return String(d.unit) === m[1]; }) || manage.has(m[1])) ? m[1] : null;
    session.page = unit === null ? "overview" : "device";
    $("overview_page").hidden = session.page !== "overview";
    $("manage_overview").hidden = session.page !== "overview";
    $("device_page").hidden = session.page !== "device";
    $("device").value = unit === null ? "" : unit;
    if (unit === null) {
      poll.clearRate();
      overview.load();
      manage.loadOverview();
      manage.loadLinks();
      return;
    }
    if (unit !== String(session.unit)) {
      session.unit = unit;
      showDevice();
      plot.reset();
      plotAdd.reset();
      table.load();
      faults.load();
      manage.loadDevice();
      actions.load();
      plotAdd.fill();
    }
    poll.start();
    plot.draw();
  }
  $("device").addEventListener("change", function () {
    location.hash = this.value === "" ? "" : "#device/" + this.value;
  });
  window.addEventListener("hashchange", route);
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

  /* Reads the devices and fills the page selector; the first time it also shows the page the hash names. */
  var first = true;
  function loadDevices() {
    return api.call("GET", "/api/devices").then(function (list) {
      var sel = $("device"), o = el("option", "Overview");
      dom.clear(sel);
      o.value = "";
      sel.appendChild(o);
      list.forEach(function (d) {
        o = el("option", "unit " + d.unit + " - " + d.name);
        o.value = d.unit;
        sel.appendChild(o);
      });
      devices = list;
      sel.value = session.page === "device" ? String(session.unit) : "";
      if (first) { first = false; route(); }
    }).catch(function (e) { dom.say("message", "Cannot read /api/devices: " + e.message); });
  }
  loadDevices();
}(dom, api, codec, session, table, plot, plotAdd, faults, actions, writer, slider, manage, overview, endpointFaults, poll));
