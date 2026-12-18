# Step 6: Observe it

> **Summary:** See what your client does to the station: the web UI, the health and readiness endpoints, Prometheus metrics and request logs, from the `elk` program, from C and from Python.

In this step we look at the station from the outside, the way you will when a test of your client fails: a web page that shows every value, two endpoints that say whether the server is alive, counters that say what clients asked, and a log of each request. At the end you can answer "what did my client send, and what did the station do with it?" without a debugger.

The HTTP endpoint is the `http` entry of the `(endpoint ...)` form in a config, and part of the endpoint
options in code. The web UI and the control API of [step 5](tutorial-faults.md) have no password: keep
the endpoint on `127.0.0.1`.

## The web UI

The web UI shows every point of the station with its decoded value, lets you write values and set faults,
and draws up to eight points as a strip chart. Start the server with it on, then open
<http://127.0.0.1:9102/> in a browser.

```bash
./elk --web pump-station.scm
```

```c
/* observe.c - serve the pump station for 10 seconds with a web UI, a log sink and metrics. */
#include <stdio.h>
#include "elk.h"

/* Receives every line the library would log. The library calls it on the thread that steps
 * the server, so keep it short. */
static void
print_log(void* user, elk_log_level_t level, const char* message)
{
	static const char* const names[] = { "debug", "info", "warn" }; /* indexed by the level */

	(void)user;
	printf("[%s] %s\n", names[level], message);
}

int
main(void)
{
	elk_t* ctx = NULL;
	const char* server = NULL;

	elk_set_log_level(ELK_LOG_DEBUG); /* also log every request */
	elk_set_log_sink(print_log, NULL);

	elk_t* config = NULL;	/* reads the file: what it returns lives in this context */
	elk_options_t loaded;

	if (elk_create(&config) != ELK_OK
	    || elk_load_config(config, ELK_CONFIG_FILE, "station.scm", &loaded) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(config));
		return 1;
	}

	/* Start from the endpoint of station.scm (Modbus TCP on 127.0.0.1:1502) and add the HTTP
	 * side to it. */
	if (loaded.endpoint_count == 0)
	{
		fprintf(stderr, "error: station.scm has no endpoint
");
		return 1;
	}

	elk_endpoint_t options = loaded.endpoints[0];

	/* The HTTP endpoint on 127.0.0.1:9102 and the web UI on its front page. The web UI also
	 * switches the control API on; neither has a password, so keep them on 127.0.0.1. */
	options.http_address = "127.0.0.1";
	options.name = "tcp";
	options.http_port = 9102;
	options.http_ui = true;

	loaded.endpoints = &options;	/* build with the endpoint as we changed it */
	loaded.endpoint_count = 1;

	if (elk_build(&loaded, &ctx) != ELK_OK)
	{
		fprintf(stderr, "error: %s\n", elk_last_error(NULL));
		return 1;
	}

	server = options.name;

	/* Serve for 10 seconds: open http://127.0.0.1:9102/ in a browser meanwhile. */
	uint64_t end_ms = elk_now_ms() + 10000;

	while (elk_now_ms() < end_ms && elk_step(ctx, 100) == ELK_OK)
	{
	}

	/* The same text as http://127.0.0.1:9102/metrics. */
	char metrics[8192];

	elk_endpoint_metrics(ctx, server, metrics, sizeof metrics, NULL);
	printf("%s", metrics);

	elk_destroy(ctx);
	elk_destroy(config);
	return 0;
}
```

```python
# observe.py - serve the pump station with a web UI, a log sink and metrics.
import elk

# Receives every line the library would log. The library calls it from the server's thread,
# so keep it short.
elk.set_log_level("debug")  # also log every request
elk.set_log_sink(lambda level, message: print(f"[{level.name.lower()}] {message}"))

# Start from the endpoint of station.scm (Modbus TCP on 127.0.0.1:1502) and add the HTTP
# endpoint on 127.0.0.1:9102 and the web UI on its front page. The web UI also switches the
# control API on; neither has a password, so keep them on 127.0.0.1.
config = elk.load_config("station.scm")
options = config.endpoints[0].options
options.http_address = "127.0.0.1"
options.http_port = 9102
options.http_ui = True

with elk.Context.build(config) as ctx:
    with ctx.endpoints[0].start() as server:
        with elk.Client(port=1502, unit=1) as plc:
            plc.read("holding", 0, "u16", count=2)  # one request, so there is something to count
            plc.read("input", 0, "u16", count=2)

        # The same text as http://127.0.0.1:9102/metrics.
        print(server.metrics())

elk.set_log_sink(None)  # back to the default: log lines go to stderr
elk.set_log_level("info")
```

- **Scheme / Bash.** `--web` serves the UI on the HTTP port of the config (9102 in `pump-station.scm`; without an `http` entry it uses 9102) and also turns on the control API of step 5.
- **C.** `observe.c` runs for 10 seconds, so open the browser quickly. It sets the HTTP address and port, and `http_ui = true` turns on the UI. A log sink and the metrics are explained below.
- **Python.** The script is over in a moment, because it only makes two requests to count; to keep the UI up, add a `time.sleep(60)` before the `print(server.metrics())` line.

In the UI, tick the tank level and the motor current to see the pump cycle in the chart. See [Web UI](../observability/web-ui.md).

## Health and metrics

The HTTP endpoint answers without a Modbus client. `/healthz` and `/readyz` are for an orchestrator,
`/metrics` is Prometheus text:

```bash
curl -s localhost:9102/healthz       # ok
curl -s localhost:9102/readyz        # ready
curl -s localhost:9102/metrics | grep -E '^elk_(requests|responses)_total'
```

```text
ok
ready
elk_requests_total{fc="3"} 1
elk_requests_total{fc="4"} 1
elk_responses_total{result="ok"} 2
elk_responses_total{result="exception"} 0
elk_responses_total{result="none"} 0
elk_responses_total{result="dropped"} 0
```

The last lines show two requests that were both answered. The programs above end by printing the same text without HTTP, with
@ref elk_endpoint_metrics "elk_endpoint_metrics()" in C and \ref elk::core::Endpoint::metrics "Endpoint.metrics()"
in Python, for a program that exports metrics itself. Counters start at zero when the server is created.
A refused request counts like any answered exception, so a test can assert on the counters instead of
reading logs ("my logger polled the input registers once a second"). The full list is in
[Metrics](../observability/metrics/metrics.md) and the endpoint in [Health, readiness and
metrics](../observability/http-endpoint.md).

For a probe that goes through the Modbus port itself, use `elk --health` (step 2). See [Health
check](../deployment/health-check.md).

## Logs

`elk -v` logs every request, and `--log-format json` writes one JSON object per line for a log
pipeline:

```bash
./elk -v --log-format json pump-station.scm
```

```text
{"ts":"2026-11-27T11:07:58.505Z","level":"debug","msg":"tcp 127.0.0.1:41718 unit=1 fc=0x04 -> ok","event":"request","link":"tcp","framing":"mbap","peer":"127.0.0.1:41718","unit":1,"fc":4,"result":"ok","exception":0,"latency_ms":0,"faults":[]}
```

In a program, logging is process-wide. By default the library writes `INFO` and `WARN` lines to the error
output. The programs above set a *log sink*, a function that receives each line instead (@ref elk_set_log_sink "elk_set_log_sink()" in
C, \ref elk::core::set_log_sink "set_log_sink()" in Python), and the level `debug`, which adds one line per
request. With the sink the output of the programs starts like this (the `[tcp]` is the id of the endpoint):

```text
[info] [tcp] HTTP endpoint on 127.0.0.1:9102 (/healthz, /readyz, /metrics)
[warn] [tcp] HTTP control API enabled on 127.0.0.1:9102: anyone who can reach this port can change device state and faults
[info] [tcp] listening on 127.0.0.1:1502 (1 device). Ctrl-C to stop.
[debug] [tcp] client 127.0.0.1:59536 connected
[debug] [tcp] tcp 127.0.0.1:59536 unit=1 fc=0x03 -> ok
[debug] [tcp] tcp 127.0.0.1:59536 unit=1 fc=0x04 -> ok
```

To get JSON lines from a program, switch the format with `elk_set_log_format(ELK_LOG_JSON)` in C or
`elk.set_log_format("json")` in Python: the sink then receives the whole JSON object as its message,
which a test can parse. A sink is called on the thread that logs, so keep it short and do not block.
See [Logs](../observability/logs.md) for the fields.

## Next

You can now watch the station while a client talks to it. Next, you will turn all of this into tests of your own code.

- [Step 7: Test your client](tutorial-test.md)
