# Health, readiness and metrics endpoint

In this page we turn on the HTTP endpoint, so that an orchestrator can ask whether elk is alive and ready, and Prometheus can scrape what it counts. The endpoint is off by default.

Add `(http ...)` to the `(endpoint ...)` section, in any mode:

```scheme
(endpoint "tcp" (transport tcp) (port 1502)
  (http (port 9102) (address "127.0.0.1")))

(device "meter" (id (modbus 1)) (point "answer" (id (modbus (holding 0))) readable writable (static 42) (note "Always 42")))
```

`port` defaults to 9102 and `address` to `"127.0.0.1"`; use `"0.0.0.0"` (or `"::"`) to reach it from
another machine or from outside a container. In the TCP modes the port must differ from the Modbus
port. The endpoint is served by the same loop that answers Modbus requests.

## Paths

| Path | Answer |
|---|---|
| `/healthz` | `200 ok` whenever the server loop runs. If the loop stalls, the request times out, so it suits a liveness probe. |
| `/readyz` | `200 ready` while the server accepts requests; `503 not ready` before it starts, while it stops, and while a [restart fault](../config/endpoint/fault-restart.md) holds the endpoint closed. Use it as a readiness probe. |
| `/metrics` | The [metrics](metrics/metrics.md), in the Prometheus text format. |

Other paths get 404 and methods other than GET and HEAD get 405. The optional
[runtime control API](api/control-api.md) under `/api/` is the exception.

## One endpoint, three uses

The probes and metrics, the [runtime control API](api/control-api.md) and the [web UI](web-ui.md)
are one HTTP server: the `(endpoint (http ...))` section, one port, one address. The keys
`control` and `ui` only decide which paths that server answers:

| Path | Served | Needs |
|---|---|---|
| `/healthz`, `/readyz`, `/metrics` | always | `(http ...)` present |
| `/api/...` | read and write tables, set values and faults | `(control on)` |
| `/` and `/index.html` (the page) | the web UI | `(ui on)`, which also turns `control` on |

The page is a client of `/api/`, so it cannot work without it. Without `control`, `/api/` answers
404 and the page is not served. Only `/api/` and the page check the `Host` and `Origin` headers; the
probe and metrics paths are never checked, so they stay usable by Prometheus and orchestrators on
any name. Both `control` and `ui` are off by default and have no authentication, so enable them only
on loopback or behind your own access control.

## Limits

A connection is closed after one response or after 2 s, and at most 4 clients are served at once.
The endpoint is meant for probes and scrapers, not as a general web server.

```bash
curl -s http://127.0.0.1:9102/metrics | grep '^elk_requests_total'
```

## Scraping with Prometheus

```yaml
scrape_configs:
  - job_name: elk
    static_configs:
      - targets: ["127.0.0.1:9102"]
```

In Kubernetes, use `/readyz` and `/healthz` as probes; see [Kubernetes](../deployment/kubernetes.md).

## Where next

Metrics say what the endpoint counts, the control API changes the simulation while it runs, and the logs say what happened to one request.

- [Metrics](metrics/metrics.md)
- [Runtime control API](api/control-api.md)
- [Logs](logs.md)
- [Config reference: http](../config/endpoint/index.md)
