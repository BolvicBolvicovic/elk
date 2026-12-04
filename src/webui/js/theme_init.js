/* Runs in <head>, before the page is drawn, so it never flashes the wrong theme: the theme saved by
   the theme button (theme.js), else the system preference. Exports nothing. */
try {
  var t = localStorage.getItem("mogbus.theme");
  if (t !== "light" && t !== "dark") { t = matchMedia("(prefers-color-scheme: light)").matches ? "light" : "dark"; }
  document.documentElement.setAttribute("data-theme", t);
} catch (e) {
  document.documentElement.setAttribute("data-theme", "dark");
}
