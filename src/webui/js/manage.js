/* Manage card: adds and removes what the server runs: devices, endpoints and remotes (overview), and on a
   device page its points, functions, Modbus objects (FIFO, file records, CANopen objects) and its assignment
   to endpoints. Every form sends one control API request and shows the
   server's refusal in the card; a successful one asks the page to read again.
   Exports init(hooks), loadOverview(), loadDevice(), and the pure deviceBody(unit, name),
   pointBody(fields), valuesOf(text), linkBody(fields), objectPath(kind, fields) for the tests.
   hooks: changed() (the page reads what it shows again: the overview or the table), open(unit) (show that
   device's page). has(unit) tells whether the unit was added from this page. */
const manage = (function (dom, api, session) {
  var $ = dom.$, el = dom.el, say = dom.say, hooks = { changed: function () { }, open: function () { } };
  const TYPES = ["u16", "s16", "u32", "s32", "float32", "u64", "s64", "float64", "bit"];

  function text(id) { return $(id).value.trim(); }
  /* A whole number from a box, or NaN. */
  function whole(s) { return /^-?\d+$/.test(s) ? Number(s) : NaN; }

  /* The body of Add device: { unit, name? }, or { error }. */
  function deviceBody(unit, name) {
    var u = whole(unit);
    if (!(u >= 0 && u <= 255)) { return { error: "Unit must be a whole number from 0 to 255" }; }
    return { body: name === "" ? { unit: u } : { unit: u, name: name } };
  }
  /* The body of Add point from the strings of the form (empty ones are left out): { body } or { error }. */
  function pointBody(f) {
    var b = { name: f.name, type: f.type }, k;
    if (f.name === "") { return { error: "A point needs a name" }; }
    if (f.space !== "") {
      b.space = f.space;
      b.address = whole(f.address);
      if (!(b.address >= 0 && b.address <= 65535)) { return { error: "Address must be a whole number from 0 to 65535" }; }
    } else if (f.address !== "") { return { error: "An address needs a table" }; }
    for (k of ["value", "min", "max"]) {
      if (f[k] === "") { continue; }
      if (isNaN(Number(f[k]))) { return { error: k + " must be a number" }; }
      b[k] = Number(f[k]);
    }
    if ((f.min === "") !== (f.max === "")) { return { error: "min and max go together" }; }
    if (f.unit !== "") { b.unit = f.unit; }
    return { body: b };
  }
  /* "1, 2 3" to [1, 2, 3]; null when something is not a whole number. */
  function valuesOf(s) {
    var parts = s.split(/[\s,]+/).filter(Boolean), out = parts.map(whole);
    return out.some(isNaN) ? null : out;
  }

  /* The body of Add endpoint or Add remote from the strings of the form: name, link, framing, address, port
     and (a remote) unit; empty ones are left out. An endpoint may be an MQTT broker (framing mqtt, on tcp only); a remote
     is a Modbus client and may not. { body } or { error }. */
  function linkBody(f, remote) {
    var b = { name: f.name }, port = whole(f.port), unit = whole(f.unit);
    if (f.name === "") { return { error: "Give it a name" }; }
    if (f.framing === "mqtt" && remote) { return { error: "A remote is a Modbus client: pick mbap, rtu or ascii" }; }
    if (f.framing === "mqtt" && f.link !== "tcp") { return { error: "An MQTT broker runs on a tcp link" }; }
    b.link = f.link;
    b.framing = f.framing;
    if (f.address !== "") { b.address = f.address; }
    if (f.port !== "") {
      if (!(port >= 0 && port <= 65535)) { return { error: "Port must be a whole number from 0 to 65535" }; }
      b.port = port;
    }
    if (remote) {
      if (!(unit >= 0 && unit <= 255)) { return { error: "Unit must be a whole number from 0 to 255" }; }
      b.unit = unit;
    }
    return { body: b };
  }
  /* The path of a Modbus object under the device on screen, from the strings of its form, or null when a number
     is missing: kind "fifo" (address), "file" (file, record) or "canopen" (node, index, subindex). */
  var OBJECT_FIELDS = { fifo: ["address"], file: ["file", "record"], canopen: ["node", "index", "subindex"] };
  var LINKS = {
    ep: { name: "m_ep_name", link: "m_ep_link", framing: "m_ep_framing", addr: "m_ep_addr", port: "m_ep_port", add: "m_ep_add" },
    rm: { name: "m_rm_name", link: "m_rm_link", framing: "m_rm_framing", addr: "m_rm_addr", port: "m_rm_port", unit: "m_rm_unit", add: "m_rm_add" }
  };
  var OBJECTS = [
    { kind: "fifo", label: "FIFO at ", ids: { address: "m_fifo_address" }, values: "m_fifo_values", add: "m_fifo_add", rm: "m_fifo_rm" },
    { kind: "file", label: "file record ", ids: { file: "m_file_file", record: "m_file_record" }, values: "m_file_values", add: "m_file_add", rm: "m_file_rm" },
    { kind: "canopen", label: "CANopen object ", ids: { node: "m_co_node", index: "m_co_index", subindex: "m_co_subindex" }, values: "m_co_values", add: "m_co_add", rm: "m_co_rm" }
  ];
  function objectPath(kind, f) {
    var nums = OBJECT_FIELDS[kind].map(function (k) { return whole(f[k]); });
    if (nums.some(function (n) { return !(n >= 0); })) { return null; }
    return "/modbus/" + (kind === "file" ? "files" : kind) + "/" + nums.join("/");
  }

  /* Sends one request; ok is shown in err on success and then() runs. */
  function send(err, method, path, body, ok, then) {
    return api.call(method, path, body).then(function () {
      say(err, ok, false);
      if (then) { then(); }
      hooks.changed();
    }).catch(function (e) { say(err, e.message); });
  }
  function base() { return session.base(); }
  function button(label, aria, fn) {
    var b = el("button", label);
    b.type = "button";
    b.setAttribute("aria-label", aria);
    b.addEventListener("click", fn);
    return b;
  }

  /* The overview card: the devices added from this page, each with Open and Remove. The device list of the
     API holds only the devices an endpoint serves, and those cannot be removed; a device added here is not
     served until an endpoint reopens, so it is not in that list, but its page works by unit id. */
  var added = [];
  function has(unit) { return added.some(function (d) { return String(d.unit) === String(unit); }); }
  function loadOverview() {
    var body = $("m_list");
    dom.clear(body);
    added.forEach(function (d) {
      var tr = el("tr"), td = el("td");
      tr.appendChild(el("td", "device"));
      tr.appendChild(el("td", "unit " + d.unit + " - " + d.name));
      td.appendChild(button("Open", "Open " + d.name, function () { hooks.open(d.unit); }));
      td.appendChild(document.createTextNode(" "));
      td.appendChild(button("Remove", "Remove device " + d.name, function () { removeDevice(d.unit); }));
      tr.appendChild(td);
      body.appendChild(tr);
    });
    if (!added.length) { var e = el("tr"), c = el("td", "No device added from this page", "muted"); c.colSpan = 3; e.appendChild(c); body.appendChild(e); }
  }
  /* The endpoints and remotes the server has, each with Remove. The endpoint that answers the request cannot
     remove itself (409 is shown); the API does not say which one it is. */
  function loadLinks() {
    return Promise.all([api.call("GET", "/api/endpoints"), api.call("GET", "/api/remotes")]).then(function (r) {
      var body = $("m_links");
      dom.clear(body);
      [["endpoint", r[0], "/api/endpoints/"], ["remote", r[1], "/api/remotes/"]].forEach(function (k) {
        k[1].forEach(function (x) {
          var tr = el("tr"), td = el("td");
          tr.appendChild(el("td", k[0]));
          tr.appendChild(el("td", x.name + (x.state ? " (" + x.state + ")" : x.address ? " " + x.address : "")));
          td.appendChild(button("Remove", "Remove " + k[0] + " " + x.name, function () {
            send("m_err", "DELETE", k[2] + encodeURIComponent(x.name), undefined, "Removed " + x.name, loadLinks);
          }));
          tr.appendChild(td);
          body.appendChild(tr);
        });
      });
    }).catch(function (e) { say("m_err", "Cannot list endpoints: " + e.message); });
  }
  function removeDevice(unit) {
    return send("m_err", "DELETE", "/api/devices/" + unit, undefined, "Removed unit " + unit, function () {
      added = added.filter(function (d) { return String(d.unit) !== String(unit); });
      loadOverview();
    });
  }
  /* The device page card: the functions with Remove, and the names the forms can pick from. */
  function loadDevice() {
    var unit = session.unit;
    return Promise.all([api.call("GET", base() + "/functions"), api.call("GET", "/api/endpoints")]).then(function (r) {
      var body = $("m_funcs"), eps = $("m_eps");
      if (unit !== session.unit) { return; }   /* the page moved to another device meanwhile */
      dom.clear(body);
      dom.clear(eps);
      r[0].functions.forEach(function (f) {
        var tr = el("tr"), td = el("td");
        tr.appendChild(el("td", f.name));
        tr.appendChild(el("td", String(f.code)));
        tr.appendChild(el("td", f.callback ? "host callback" : f.cases + " case" + (f.cases === 1 ? "" : "s")));
        td.appendChild(button("Remove", "Remove function " + f.name, function () {
          send("m_derr", "DELETE", "/api/devices/" + unit + "/functions/" + encodeURIComponent(f.name), undefined, "Removed " + f.name, loadDevice);
        }));
        tr.appendChild(td);
        body.appendChild(tr);
      });
      if (!r[0].functions.length) { var e = el("tr"), c = el("td", "No functions", "muted"); c.colSpan = 4; e.appendChild(c); body.appendChild(e); }
      r[1].forEach(function (ep) { var o = el("option"); o.value = ep.name; eps.appendChild(o); });
    }).catch(function (e) { say("m_derr", "Cannot list functions: " + e.message); });
  }
  /* The names of the points of the table on screen, for the Remove point box. */
  function names(list) {
    var dl = $("m_names");
    dom.clear(dl);
    list.forEach(function (n) { var o = el("option"); o.value = n; dl.appendChild(o); });
  }

  function init(h) {
    hooks = h;
    TYPES.forEach(function (t) { $("m_pt_type").appendChild(el("option", t)); });
    $("m_dev_add").addEventListener("click", function () {
      var r = deviceBody(text("m_dev_unit"), text("m_dev_name"));
      if (r.error) { say("m_err", r.error); return; }
      send("m_err", "POST", "/api/devices", r.body, "Added unit " + r.body.unit + "; attach it to an endpoint on its page to serve it", function () {
        added.push({ unit: r.body.unit, name: r.body.name || "unit-" + r.body.unit });
        loadOverview();
      });
    });
    $("m_dev_rm").addEventListener("click", function () {
      var u = whole(text("m_dev_rmunit"));
      if (!(u >= 0 && u <= 255)) { say("m_err", "Unit must be a whole number from 0 to 255"); return; }
      removeDevice(u);
    });
    /* Add endpoint and Add remote: the ids of their boxes, by field. */
    [[LINKS.ep, false, "/api/endpoints"], [LINKS.rm, true, "/api/remotes"]].forEach(function (k) {
      $(k[0].add).addEventListener("click", function () {
        var r = linkBody({ name: text(k[0].name), link: $(k[0].link).value, framing: $(k[0].framing).value,
          address: text(k[0].addr), port: text(k[0].port), unit: k[1] ? text(k[0].unit) : "" }, k[1]);
        if (r.error) { say("m_err", r.error); return; }
        send("m_err", "POST", k[2], r.body, "Added " + r.body.name, loadLinks);
      });
    });
    /* Modbus objects: the ids of the boxes by field, and of Add and Remove. */
    OBJECTS.forEach(function (k) {
      var get = function () {
        var f = {}, path;
        Object.keys(k.ids).forEach(function (n) { f[n] = text(k.ids[n]); });
        path = objectPath(k.kind, f);
        if (path === null) { say("m_derr", "Fill in " + Object.keys(k.ids).join(", ") + " with whole numbers"); }
        return path === null ? null : { path: base() + path, label: k.label + Object.keys(k.ids).map(function (n) { return f[n]; }).join("/") };
      };
      $(k.add).addEventListener("click", function () {
        var t = get(), v = valuesOf($(k.values).value);
        if (t === null) { return; }
        if (v === null) { say("m_derr", "Values must be whole numbers"); return; }
        send("m_derr", "PUT", t.path, { values: v }, "Added " + t.label);
      });
      $(k.rm).addEventListener("click", function () {
        var t = get();
        if (t !== null) { send("m_derr", "DELETE", t.path, undefined, "Removed " + t.label); }
      });
    });
    $("m_pt_add").addEventListener("click", function () {
      var r = pointBody({ name: text("m_pt_name"), type: $("m_pt_type").value, space: $("m_pt_space").value, address: text("m_pt_addr"),
        value: text("m_pt_value"), unit: text("m_pt_unit"), min: text("m_pt_min"), max: text("m_pt_max") });
      if (r.error) { say("m_derr", r.error); return; }
      send("m_derr", "POST", base() + "/points", r.body, "Added " + r.body.name);
    });
    $("m_pt_rm").addEventListener("click", function () {
      var n = text("m_pt_rmname");
      if (n === "") { say("m_derr", "Name the point to remove"); return; }
      send("m_derr", "DELETE", base() + "/points/" + encodeURIComponent(n), undefined, "Removed " + n);
    });
    $("m_fn_add").addEventListener("click", function () {
      var code = whole(text("m_fn_code")), n = text("m_fn_name");
      if (n === "" || !(code >= 1 && code <= 127)) { say("m_derr", "A function needs a name and a code from 1 to 127"); return; }
      send("m_derr", "POST", base() + "/functions", { name: n, code: code, cases: $("m_fn_cases").value }, "Added " + n, loadDevice);
    });
    [["m_att_attach", "PUT", "Attached to "], ["m_att_detach", "DELETE", "Detached from "]].forEach(function (a) {
      $(a[0]).addEventListener("click", function () {
        var n = text("m_att_name");
        if (n === "") { say("m_derr", "Name the endpoint"); return; }
        send("m_derr", a[1], base() + "/endpoints/" + encodeURIComponent(n), undefined, a[2] + n);
      });
    });
  }

  return { init, loadOverview, loadLinks, loadDevice, names, has, linkBody, objectPath, deviceBody, pointBody, valuesOf };
}(dom, api, session));
