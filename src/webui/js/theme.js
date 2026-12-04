/* Header: the favicon (a copy of the logo) and the light/dark theme button, whose choice is saved for
   theme_init.js. Exports nothing. */
(function (dom) {
  var btn = dom.$("theme");
  try {
    var logo = dom.$("logo-icon").cloneNode(true);
    logo.removeAttribute("id");
    dom.$("favicon").href = "data:image/svg+xml," + encodeURIComponent(new XMLSerializer().serializeToString(logo));
  } catch (e) { /* favicon is cosmetic */ }
  function show() {
    btn.textContent = document.documentElement.getAttribute("data-theme") !== "light" ? "Light" : "Dark";
  }
  btn.addEventListener("click", function () {
    var next = document.documentElement.getAttribute("data-theme") === "light" ? "dark" : "light";
    document.documentElement.setAttribute("data-theme", next);
    try { localStorage.setItem("mogbus.theme", next); } catch (e) { /* storage may be blocked */ }
    show();
  });
  show();
}(dom));
