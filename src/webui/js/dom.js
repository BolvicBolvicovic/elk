/* DOM helpers. Text reaches the page only through textContent, never innerHTML: names, notes and
   error messages come from the server and are never parsed as markup. */
const dom = (function () {
  const SVGNS = "http://www.w3.org/2000/svg";

  function $(id) { return document.getElementById(id); }
  /* A new element, with text and class name when given. */
  function el(tag, text, cls) {
    var e = document.createElement(tag);
    if (text !== undefined) { e.textContent = String(text); }
    if (cls) { e.className = cls; }
    return e;
  }
  /* A new SVG element with attributes attrs and text when given. */
  function svg(tag, attrs, text) {
    var e = document.createElementNS(SVGNS, tag);
    Object.keys(attrs || {}).forEach(function (k) { e.setAttribute(k, String(attrs[k])); });
    if (text !== undefined) { e.textContent = String(text); }
    return e;
  }
  function clear(n) { while (n.firstChild) { n.removeChild(n.firstChild); } }
  /* Shows text in element id: green when bad is false, red otherwise. */
  function say(id, text, bad) {
    var n = $(id);
    n.textContent = text;
    n.className = bad === false ? "good" : "err";
  }
  /* The trimmed value of input id as a decimal number, NaN when it is not one. */
  function number(id) {
    var s = $(id).value.trim();
    return /^-?\d+(\.\d+)?([eE][-+]?\d+)?$/.test(s) ? Number(s) : NaN;
  }

  return { $, el, svg, clear, say, number };
}());
