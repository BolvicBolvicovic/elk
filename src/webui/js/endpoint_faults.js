/* Endpoint fault controls: a chip per fault that is set, and the form that sets one. Shared by the
   web UI overview and the playground (docs/dev/webui.md); it builds only DOM, the page owns the
   data and the calls. faults is [{ name, percent, scheduled, delay_ms }] (a scheduled fault fires
   by its schedule, so its chip says "scheduled" instead of a percent), onSet(name, params) and
   onClear(name) are the page's calls.
   Exports: controls(faults, onSet, onClear). */
const endpointFaults = (function (dom) {
  const KINDS = ["delay", "drop", "disconnect", "corrupt", "restart"];
  const FIELDS = { delay: ["percent", "delay_ms"], restart: ["percent", "delay_ms"] };
  const el = dom.el;

  /* Drops the focus inside the card so the graph rebuilds it after the next read. */
  function unfocus(box) {
    if (box.contains(document.activeElement)) { document.activeElement.blur(); }
  }

  function controls(faults, onSet, onClear) {
    var box = el("div", undefined, "ef-controls");
    (faults || []).forEach(function (f) {
      var text = f.name + " " + (f.scheduled ? "scheduled" : f.percent + "%");
      if (f.name === "delay") { text += " " + f.delay_ms + " ms"; }
      if (f.name === "restart") { text += " " + f.delay_ms + " ms down"; }
      var chip = el("button", text + " ×", "ef-chip");
      chip.type = "button";
      chip.title = "Clear this endpoint fault";
      chip.setAttribute("aria-label", "Clear endpoint fault " + f.name);
      chip.addEventListener("click", function () {
        unfocus(box);
        onClear(f.name);
      });
      box.appendChild(chip);
    });

    var add = el("details", undefined, "ef-add");
    add.appendChild(el("summary", "+ endpoint fault"));
    var form = el("form", undefined, "ef-form");
    var kind = el("select");
    kind.setAttribute("aria-label", "Endpoint fault kind");
    KINDS.forEach(function (name) { kind.appendChild(new Option(name)); });
    var field = function (name, value, min, max) {
      var label = el("label", name.replace("_", " ") + " ");
      var input = el("input");
      Object.assign(input, { type: "number", name: name, value: value, min: min, max: max });
      label.appendChild(input);
      return label;
    };
    var fields = { percent: field("percent", 100, 1, 100), delay_ms: field("delay_ms", 500, 0, 60000) };
    var used = function () { return FIELDS[kind.value] || ["percent"]; };
    var show = function () {
      Object.keys(fields).forEach(function (name) { fields[name].hidden = used().indexOf(name) < 0; });
    };
    kind.addEventListener("change", show);
    show();
    var set = el("button", "Set");
    set.type = "submit";
    form.appendChild(kind);
    Object.keys(fields).forEach(function (name) { form.appendChild(fields[name]); });
    form.appendChild(set);
    form.addEventListener("submit", function (e) {
      e.preventDefault();
      var params = {};
      used().forEach(function (name) { params[name] = Number(fields[name].querySelector("input").value); });
      add.open = false;
      unfocus(box);
      onSet(kind.value, params);
    });
    add.appendChild(form);
    box.appendChild(add);
    return box;
  }

  return { controls: controls };
}(dom));
