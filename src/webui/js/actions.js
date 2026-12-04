/* Actions card: the point actions of the device on screen and their parameters, which take effect
   from the action's next run. The card is hidden when the device has none.
   Exports load(). */
const actions = (function (dom, api, session) {
  var $ = dom.$, el = dom.el, say = dom.say;

  function load() {
    var gen = session.gen;
    api.all(session.base() + "/actions", "actions").then(function (list) {
      var body = $("actions");
      if (gen !== session.gen) { return; }
      dom.clear(body);
      $("actions_panel").hidden = !list.length;
      list.forEach(function (a) {
        var tr = el("tr"), td = el("td");
        tr.appendChild(el("td", a.space + " " + a.address));
        tr.appendChild(el("td", a.event));
        tr.appendChild(el("td", a.name || "(inline)"));
        a.params.forEach(function (p) {
          var inp = el("input"), b = el("button", "Set"), lab = el("label", p.name + " ");
          inp.value = p.value;
          inp.size = 8;
          inp.setAttribute("aria-label", "Value of " + p.name);
          b.type = "button";
          b.setAttribute("aria-label", "Set " + p.name);
          b.addEventListener("click", function () {
            var v = inp.value.trim();
            if (!/^-?\d+(\.\d+)?([eE][-+]?\d+)?$/.test(v)) { say("aerr", "Value must be a number" + (p.type === "bool" ? " (0 or 1)" : "")); return; }
            api.call("PUT", session.base() + "/actions/" + a.space + "/" + a.address + "/" + a.event, { name: p.name, value: Number(v) })
              .then(function () { say("aerr", "Set " + p.name, false); })
              .catch(function (e) { say("aerr", e.message); });
          });
          lab.appendChild(inp);
          td.appendChild(lab);
          td.appendChild(b);
          td.appendChild(document.createTextNode(" "));
        });
        if (!a.params.length) { td.textContent = "none"; td.className = "muted"; }
        tr.appendChild(td);
        body.appendChild(tr);
      });
    }).catch(function (e) { say("aerr", "Cannot list actions: " + e.message); });
  }

  return { load };
}(dom, api, session));
