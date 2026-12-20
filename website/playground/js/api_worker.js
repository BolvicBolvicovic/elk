/* The control API of the playground: the same { call, all } as src/webui/js/api.js (which the --web
   page uses over fetch), over the runtime worker instead. A call posts { type: "http", id, method,
   path, body } to the worker, which sends it to the control API of the context it belongs to
   (website/playground/js/elk.js, apiCall) and answers { type: "http-reply", id, status, body } or
   { type: "http-reply", id, error }. main.js hands every new worker to attach() and every
   "http-reply" message to reply(). A status other than 2xx rejects with the server's error message,
   as api.js does; a call still waiting when the worker is replaced or stopped rejects too. */
const api = (function () {
  var worker = null, last = 0, waiting = {};

  /* Fails what waits for the worker that is going away. */
  function drop(why) {
    Object.keys(waiting).forEach(function (id) { waiting[id].reject(new Error(why)); });
    waiting = {};
  }
  function attach(w) {
    drop("the runtime restarted");
    worker = w;
  }
  function reply(data) {
    var w = waiting[data.id];
    if (!w) { return; }
    delete waiting[data.id];
    if (data.error !== undefined) { w.reject(new Error(data.error)); return; }
    var j = {};
    try { j = JSON.parse(data.body); } catch (e) { /* an empty or non-JSON body is {} */ }
    if (data.status < 200 || data.status > 299) { w.reject(new Error(j.error || "HTTP " + data.status)); return; }
    w.resolve(j);
  }
  function call(method, path, body) {
    return new Promise(function (resolve, reject) {
      if (!worker) { reject(new Error("the runtime is not running")); return; }
      var id = ++last;
      waiting[id] = { resolve: resolve, reject: reject };
      worker.postMessage({ type: "http", id: id, method: method, path: path, body: body === undefined ? "" : body });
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

  return { call, all, attach, reply };
}());
