/* The overview page: this server, its connected clients, its devices and the context's remotes,
   drawn by graph.js from /api/devices, /api/remotes and /metrics, read again every second while the
   overview is on screen, not paused and the tab is visible. A click on a device card opens its page.
   Exports: init(hooks), load(). Hooks: select(unit). */
const overview = (function (dom, api, session, graph) {
  var view = null, hooks = {}, busy = false;

  /* The samples of metric name in Prometheus text, as { labels, value }. */
  function samples(text, name) {
    var out = [];
    text.split("\n").forEach(function (line) {
      if (line.indexOf(name) !== 0) { return; }
      var m = /^([a-z_]+)(\{[^}]*\})? (\S+)$/.exec(line);
      if (m && m[1] === name) { out.push({ labels: m[2] || "", value: Number(m[3]) }); }
    });
    return out;
  }
  function sum(text, name) {
    return samples(text, name).reduce(function (n, s) { return n + s.value; }, 0);
  }
  function plural(n, word) { return n + " " + word + (n === 1 ? "" : "s"); }

  function draw(devices, remotes, metrics) {
    var info = samples(metrics, "mogbus_info")[0];
    var transport = info ? (/transport="([^"]*)"/.exec(info.labels) || [])[1] : "";
    var connections = sum(metrics, "mogbus_connections_active");
    var requests = sum(metrics, "mogbus_responses_total");
    var units = devices.map(function (d) { return "device:" + d.unit; });
    var server = { id: "server", kind: "server", title: "this server", links: units, count: requests,
                   lines: [{ text: transport || "server", cls: "mono" },
                           { text: plural(connections, "connection") + " · " + plural(requests, "request"), cls: "faint" }] };
    var clients = connections ? [{ id: "clients", kind: "client", title: "Modbus clients", links: ["server"],
                                   lines: [{ text: connections + " connected", cls: "faint" }] }] : [];
    view.render([
      { title: "Clients", cards: clients },
      { title: "Servers", cards: [server] },
      { title: "Devices", cards: devices.map(function (d) {
        var reqs = samples(metrics, "mogbus_device_requests_total").filter(function (s) { return s.labels === "{unit=\"" + d.unit + "\"}"; })[0];
        var open = dom.el("button", "open", "link graph-open");
        open.type = "button";
        open.setAttribute("aria-label", "Open " + d.name);
        open.addEventListener("click", function () { hooks.select(d.unit); });
        var counts = Object.keys(d.points).filter(function (k) { return d.points[k]; }).map(function (k) { return d.points[k] + " " + k; });
        return { id: "device:" + d.unit, kind: "device", title: d.name || "device", head: [open],
                 open: function () { hooks.select(d.unit); },
                 on: String(d.unit) === String(session.unit), count: reqs ? reqs.value : undefined,
                 lines: [{ text: "unit " + d.unit, cls: "faint" }, { text: counts.join(" · ") || "no points", cls: "faint" }] };
      }) },
      { title: "Remotes", cards: remotes.map(function (r) {
        return { id: "remote:" + r.name, kind: "remote", title: r.name, bad: !r.ok, count: r.sent,
                 lines: [{ text: r.last_error || (r.ok ? "replying" : "no reply yet"), cls: "faint" },
                         { text: r.sent + " sent · " + r.ok_replies + " ok · " + r.failed + " failed", cls: "faint" }] };
      }) },
    ]);
  }

  /* Reads the three sources once and draws; a tick is skipped while the previous one runs. */
  function load() {
    if (busy) { return; }
    busy = true;
    Promise.all([
      api.call("GET", "/api/devices"),
      api.call("GET", "/api/remotes"),
      fetch("/metrics").then(function (r) { return r.ok ? r.text() : ""; }),
    ]).then(function (r) { draw(r[0], r[1], r[2]); })
      .catch(function () { /* the poller of the table reports a lost server */ })
      .then(function () { busy = false; });
  }
  function init(h) {
    hooks = h;
    view = graph.create(dom.$("graph"), "No device.");
    setInterval(function () { if (session.page === "overview" && !session.paused && !document.hidden) { load(); } }, 1000);
  }

  return { init: init, load: load };
}(dom, api, session, graph));
