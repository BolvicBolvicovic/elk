/* The overview page: this server, its connected clients, its devices and the context's remotes,
   drawn by graph.js from /api/devices, /api/remotes, /api/endpoints, /api/endpoint/faults and /metrics, read again
   every second while the overview is on screen, not paused and the tab is visible. The server card
   lists the state of each endpoint of the context and a remote card shows its state. A click on a
   device card opens its page. The server card's endpoint fault controls are the shared module.
   Exports: init(hooks), load(). Hooks: select(unit). */
const overview = (function (dom, api, session, graph, endpointFaults) {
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

  function setFault(kind, params) {
    api.call("PUT", "/api/endpoint/faults/" + kind, params).then(function () {
      dom.say("message", "Set endpoint fault " + kind, false);
      load();
    }).catch(function (e) { dom.say("message", e.message); });
  }
  function clearFault(kind) {
    api.call("DELETE", "/api/endpoint/faults/" + kind).then(function () {
      dom.say("message", "Cleared endpoint fault " + kind, false);
      load();
    }).catch(function (e) { dom.say("message", e.message); });
  }

  function draw(devices, remotes, endpoints, metrics, faultList) {
    var info = samples(metrics, "elk_info")[0];
    var link = info ? (/link="([^"]*)"/.exec(info.labels) || [])[1] : "";
    var framing = info ? (/framing="([^"]*)"/.exec(info.labels) || [])[1] : "";
    var transport = !link ? "" : framing === "mbap" ? link : framing + "-" + link;
    var connections = sum(metrics, "elk_connections_active");
    var requests = sum(metrics, "elk_responses_total");
    var units = devices.map(function (d) { return "device:" + d.unit; });
    var faults = faultList.map(function (f) {
      return { name: f.kind, percent: f.percent, scheduled: f.scheduled, delay_ms: f.delay_ms };
    });
    var states = endpoints.map(function (e) {
      return { text: e.name + ": " + e.state + (e.detail ? " (" + e.detail + ")" : ""), cls: "faint" };
    });
    var server = { id: "server", kind: "server", title: "this server", links: units, count: requests,
                   bad: endpoints.some(function (e) { return e.state === "down" || e.state === "stopped"; }),
                   lines: [{ text: transport || "server", cls: "mono" },
                           { text: plural(connections, "connection") + " · " + plural(requests, "request"), cls: "faint" }]
                     .concat(endpoints.length > 1 ? states : []),
                   body: [endpointFaults.controls(faults, setFault, clearFault)] };
    var clients = connections ? [{ id: "clients", kind: "client", title: "Modbus clients", links: ["server"],
                                   lines: [{ text: connections + " connected", cls: "faint" }] }] : [];
    view.render([
      { title: "Clients", cards: clients },
      { title: "Servers", cards: [server] },
      { title: "Devices", cards: devices.map(function (d) {
        var reqs = samples(metrics, "elk_device_requests_total").filter(function (s) { return s.labels === "{unit=\"" + d.unit + "\"}"; })[0];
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
        return { id: "remote:" + r.name, kind: "remote", title: r.name, bad: r.state === "down", count: r.sent,
                 lines: [{ text: r.state + (r.last_error ? ": " + r.last_error : r.state === "starting" ? ": no request yet" : ""), cls: "faint" },
                         { text: r.sent + " sent · " + r.ok_replies + " ok · " + r.failed + " failed", cls: "faint" }] };
      }) },
    ]);
  }

  /* Reads the four sources once and draws; a tick is skipped while the previous one runs. */
  function load() {
    if (busy) { return; }
    busy = true;
    Promise.all([
      api.call("GET", "/api/devices"),
      api.call("GET", "/api/remotes"),
      api.call("GET", "/api/endpoints"),
      fetch("/metrics").then(function (r) { return r.ok ? r.text() : ""; }),
      api.call("GET", "/api/endpoint/faults"),
    ]).then(function (r) { draw(r[0], r[1], r[2], r[3], r[4].faults || []); })
      .catch(function () { /* the poller of the table reports a lost server */ })
      .then(function () { busy = false; });
  }
  function init(h) {
    hooks = h;
    view = graph.create(dom.$("graph"), "No device.");
    setInterval(function () { if (session.page === "overview" && !session.paused && !document.hidden) { load(); } }, 1000);
  }

  return { init: init, load: load };
}(dom, api, session, graph, endpointFaults));
