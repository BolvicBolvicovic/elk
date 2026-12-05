/* The only state the modules share; everything else is private to its module.
   - page: "overview" (the graph) or "device" (the device unit), from the URL hash (main.js);
   - unit, space: the device and table of the device page (written by main.js);
   - view: "table" or "plot" (main.js);
   - paused: polling stopped by the Pause button (main.js);
   - gen: generation of what is on screen, bumped by table.load(); a reply to a request started under
     an older generation is dropped. */
const session = {
  page: "overview",
  unit: null,
  space: "holding",
  view: "table",
  paused: false,
  gen: 0,
  /* Prefix of the control API paths of the device on screen. */
  base: function () { return "/api/devices/" + session.unit; },
};
