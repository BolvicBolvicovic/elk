/* The control API over fetch: JSON both ways; a status other than 2xx rejects with the server's
   error message. */
const api = (function () {
  function call(method, path, body) {
    var o = { method: method, headers: { "Accept": "application/json" } };
    if (method !== "GET") {
      o.headers["Content-Type"] = "application/json";
      if (body !== undefined) { o.body = JSON.stringify(body); }
    }
    return fetch(path, o).then(function (r) {
      return r.json().catch(function () { return {}; }).then(function (j) {
        if (!r.ok) { throw new Error(j.error || "HTTP " + r.status); }
        return j;
      });
    });
  }
  /* Every item of a paged list: GETs path with from= until next is null, concatenating j[key]. */
  function all(path, key) {
    var acc = [], sep = path.indexOf("?") < 0 ? "?" : "&";
    function more(from) {
      return call("GET", path + sep + "from=" + from).then(function (j) {
        acc = acc.concat(j[key]);
        return j.next === null ? acc : more(j.next);
      });
    }
    return more(0);
  }

  return { call, all };
}());
