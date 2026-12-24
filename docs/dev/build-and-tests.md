# Build system and tests

Robustness evidence beyond the unit tests:

- **Fuzzing:** `tests/fuzz/fuzz_{pdu,mbap,rtu,ascii,mqtt}.c` are libFuzzer harnesses (ASan + UBSan) for the PDU
  handler with a device that has every feature, the MBAP request/response path, RTU codec and stream
  framer (fed in fuzzer-chosen chunks with simulated gaps), ASCII scanning/decoding, and the MQTT
  packet parsers and payload parser (`util/mqtt_wire`). Each checks
  invariants (response sizes, echoed function codes, encode/decode round trips). `make fuzz` builds
  them in `build/fuzz/`, `make fuzz-run FUZZ_SECONDS=N` seeds them with one valid request per FC
  and runs each (`tools/fuzz.py`) for N s, in parallel (at most `FUZZ_JOBS`, default `nproc`); the CI `fuzz` job runs
  30 s each per push, restoring and saving the corpus (`build/fuzz/corpus`) with `actions/cache`, and
  uploads crash reproducers. The longer run happens only at release: the `fuzz` job of
  `.github/workflows/release.yml` runs every harness for 120 s at once (`FUZZ_JOBS` = number of
  harnesses) on the same corpus; a crash does not block `publish` but warns and opens (or comments
  on) a GitHub issue (see [Releases](release.md)); there is no scheduled fuzzing. Replay a reproducer with `build/fuzz/fuzz_NAME FILE`.
- **Malformed and fragmented frames:** `tests/robustness.c` runs every network transport in-process
  through the API: a request sent one byte at a time is answered, and after seeded random garbage
  (biased to frame-start bytes) in random chunks or datagrams, and frames split across datagrams,
  the server still answers a valid request.
- **Load and stability:** `tools/modbus_probe.py load` runs N concurrent TCP clients for a duration and reports
  throughput, latency percentiles, errors and the server's RSS (start, peak, end); it fails on any
  error or memory growth. CI runs 32 clients for 5 s; run it for hours for a soak test. On a laptop
  the Python client tops out near 26 000 req/s against one elk with flat RSS (about 10 MB).
- **Interoperability:** `examples/interop/pymodbus_interop.py` checks every supported FC through
  pymodbus on all six network transports (CI job `interop`), and `examples/interop/mqtt_interop.py` drives the MQTT broker
  endpoint with paho-mqtt (wildcards, retained values, writes at QoS 0, 1 and 2, the login, TLS) and the mosquitto tools,
  in the same job.

`make` builds `elk`; `make lib` builds `libelk.a` and `libelk.so` from the same
objects (compiled `-fPIC -fvisibility=hidden`, so only `ELK_API` symbols are exported), and
`make lib-check` builds `examples/embed_tcp.c` and `examples/tutorial/pump_station.c` against both, runs them and checks the exported symbols.
How to run the tests, with the scopes, the parallel runner and the sanitizers, is in [Running the tests](../user/building.md#running-the-tests).

Writing tests (vtest, `vlib/vtest.h`):

- Prefer `ASSERT_EQ(a, b)`: it prints both sides on failure, and the type of `a` picks the comparison (signed or unsigned integers, floating point, `char*` as strings, other pointers by address), so put the computed value first and a literal second. `ASSERT_EQ(a, b, n)` compares `n` bytes and prints the first difference. `ASSERT_EQ(cond)` is a plain `ASSERT`; keep it for compound conditions. The two sides are macro arguments, evaluated in an unspecified order: when one side reads what the other writes (`ASSERT_EQ(fill(buf), strlen(buf))`), store the call in a local first.
- `ASSERT_MSG(cond, fmt, ...)` adds context (the input, the error text) that the failing expression does not show.
- Release what a test acquires with `DEFER(fn, arg)` instead of cleanup code at the end, so a failing assert does not leak sockets, threads or servers into the rest of a whole-suite run. `DEFER` is a declaration bound to its enclosing block: it runs last in, first out when the block exits (end, `return`, `break`, `continue`) while the block's locals are alive, so `arg` may point to them, and on a failing assert all pending cleanups run before the jump. The callbacks in `tests/tests_utils/test_support.h` take the address of the variable and read its current value: `DEFER(ts_defer_destroy, &ctx)` (a `elk_t*`), `ts_defer_server_close`, `ts_defer_client_close`, `ts_defer_arena_release` and `ts_defer_close_fd` (`&fd`, an `int`) release it and reset it to NULL (or -1), so a test that closes early only has to call the helper itself or set the variable back; `ts_defer_server_cleanup` takes a `ts_server_t*` and `ts_defer_unlink` a path buffer. Defer right after acquiring, and do not DEFER one variable twice in a block: both cleanups would see its last value, so close it (`ts_defer_close_fd(&fd)`) before reassigning. A `DEFER` in a loop body or a bare block ends with that iteration or block, and it cannot be the only statement of an unbraced `if`/`for`/`while` nor directly follow a label. At most 32 cleanups are pending at once.
- A test file whose tests all need a context declares it with `TS_CONTEXT_PER_TEST(ts_ctx)`: a `PRE_TEST` makes `ts_ctx` before every test of the file and a `POST_TEST` destroys it after the test and its `DEFER` cleanups, a failing test included. Every test runs in its own process, so nothing is shared between tests. A test that builds a context (`elk_build()`), needs a second one, or tests `elk_create()` itself makes its own with a different name.
- A helper that returns a resource to its caller (a started server, a config file) cannot `DEFER` it: the cleanup would run when the helper returns. The helper registers a test-end cleanup with `vtest_defer(fn, arg, __LINE__)` (`ts_defer_remove(path)` does it for a file), whose `arg` must outlive the helper (a static, arena or heap object, or a value), or the test passes its variable in (`elk_t* ctx = NULL; DEFER(ts_defer_destroy, &ctx); dev = make_device(&ctx);`).
- A test of timing (gaps between bytes, pacing, delays) should not sleep and hope the machine keeps up. `os_clock_fake()` (`src/os/os_time.h`) freezes the monotonic clock of the process; the test then steps its own context, `ts_settle(ctx)` after writing to it and `ts_clock_run(ctx, us)` to let time pass, and ends with `os_clock_real()` in its cleanup. `ts_line_start()` serves an fd link and `ts_sim_start()` (`test_config.h`) a config text. It works only for a context the test steps itself, not for a forked server, the `elk` binary or a stepper thread. CPU-usage checks, tests of threads or of sleeping itself, and loops that poll for a condition stay on real time.
- A test drives the library through `include/` and `tests/tests_utils/`. One that needs the device object behind a name (to hand it to a module under test), or to send it a request without an endpoint, uses `ts_device()` and `ts_request()` of `tests/tests_utils/test_internal.h`; `tools/check_deps.sh` lets no other test file include `api/elk_internal.h`.
- A test names a link and framing pair with the `TS_*` constants of `test_support.h` (`TS_TCP`, `TS_RTU_UDP`, ...), which are made of the public `elk_link_t` and `elk_framing_t`; the internal `transport_t` is for the test of the endpoint module.
- A table-driven test that includes `tests/tests_utils/test_case.h` sets `test_case` before each row; its `ASSERT` names the row in the failure output. The typed `ASSERT_EQ(a, b)` does not, so inside such a loop use `ASSERT_EQ(cond)` or `ASSERT_MSG(..., "case: %s", test_case)`.
`make asan` builds separate `.asan.o` objects and runs the tests under ASan + UBSan; s7 is
compiled without sanitizers because UBSan reports a misaligned load in its `local_strncmp`.
Compilations emit `.d` dependency files (`-MMD -MP`), so editing a header rebuilds every
object that includes it. CI (`.github/workflows/ci.yml`) starts only for code paths, and its
`changes` job (`tools/changes.sh ci`, sharing one file-to-category table with the `make tests` scope selection) skips the build and test jobs when C files changed only in
comments or only packaging files changed. It runs these checks plus a `WITH_TLS=0` job
with no OpenSSL install step, which also runs `WITH_CONFIG=0` (and `WITH_CONFIG=0 WITH_TLS=0`) tests. The Makefile is based on the one `vlib/gen_makefile.py` creates, but finds
sources recursively because modules have sub-folders. `WITH_TLS=auto` (default) detects OpenSSL
via `pkg-config`; `WITH_TLS=1` requires it and fails early otherwise, while `WITH_TLS=0` compiles
only the no-TLS stub and omits OpenSSL flags/libraries. `WITH_CONFIG=1` (default) or `0`: with `0` the
Makefile skips `src/config/*`, `main.c` and s7, so there is no `elk`
binary, `make` builds the libraries, and `make tests` builds the test binary without the tests that need
the config loader or the binary (`config`, the `*_cli`, `tcp_server`, `*_tcp_server`, `udp_server`, `*_udp_server` and `machine_e2e` test files).
The `elk` binary is `main.o` linked with a static library of the same build variant (`libelk.a` in a prod build, else `libelk.dev.a`, `libelk.notls.asan.a`, ...; `make clean` removes them all), never with the `.so`. Object files are tagged per TLS (`.notls`) and config (`.nocfg`) setting, and `.build-mode` records
both, so switching configurations without a clean rebuild is safe. s7 is compiled with its own relaxed flags
(`-DWITH_SYSTEM_EXTRAS=0 -DWITH_C_LOADER=0`, so even s7's file and OS functions are off).

Release builds are reproducible (`tools/check_reproducible.sh`, CI job `reproducible`); the rules that keep them so and the release
process are in [Releases](release.md#rules-that-keep-builds-reproducible). `elk --version` prints the `elk_version()` string plus the
`git describe` revision, which only `main.o` receives.
The `Dockerfile` (digest-pinned Debian base, non-root UID 10001, `elk --health` check),
`deploy/docker-compose.yml` and `deploy/kubernetes/elk.yaml` are verified by the `docker` CI job;
see [Run elk in Docker](../user/deployment/docker.md).

The vendored s7 is a trimmed copy of version 10.6 (the notice at the top of `third_party/s7/s7.h`
says what was removed): about 11,000 lines of `s7.c` instead of 96,000. It is maintained here and
is not a drop-in replacement for upstream: taking a newer s7 means redoing the cut, which is
mechanical (keep what `s7_read`, `s7_object_to_string` and the accessors declared in `s7.h` reach).
Change it only to fix a reader or printer problem, and never add back anything that evaluates code.
