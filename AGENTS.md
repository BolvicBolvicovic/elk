# AGENTS.md

Read the relevant docs before changing semantics or adding features:
- Architecture, module dependencies, and C coding rules (the full rules; section 3 below is the short list): `docs/dev/architecture.md`
- Documentation and Doxygen rules: `docs/dev/docs.md`
- Release, packaging, and reproducibility rules: `docs/dev/release.md`
- Web UI and WASM playground rules: `docs/dev/webui.md`, `docs/dev/wasm.md`
- User/protocol specs: `docs/user/{config,modbus,transports,library,python,observability,deployment,windows}/`

## 1. PR & Git Workflow
- **Always use reviewed PRs:** Branch from `origin/main`, push your branch, and open a PR. Never commit/push to `main` and never merge a PR (the user merges after review).
- **Keep PRs small and single-concern:** Split multi-step work into reviewable PRs that each build and pass CI independently (e.g., OS primitive -> feature -> test/tool). Include docs and tests in the same PR as behavior changes. Unrelated changes never share a PR.
- **PR descriptions:** State what changed and why, what was checked locally (commands + results), and what was not checked. Mark as draft only while incomplete.
- **After pushing:** Monitor CI (`gh run list` / `gh run watch`) and fix failures. Only work on GitHub issues when the user explicitly names one.

## 2. Hard Invariants (Never Violate)
- **No `malloc`/`free`/`new`/`delete`:** Use vlib arenas (`ARENA_*`). `ARENA_IMPL` belongs only in `src/util/arena_impl.c` and `vlib/vtest.c`. Request handling must never allocate. `src/main.c` owns no arenas.
- **Strict layer boundaries (`tools/check_deps.sh`):**
  - `tools/check_deps.sh` (`check_tree()`) is the source of truth for which module may include which; `docs/dev/architecture.md` explains it. In short: `endpoint -> proto -> net`, `proto -> modbus -> device`, `endpoint -> mqtt -> net`, `net -> webui`, `config -> device, endpoint`, `client -> modbus, net/net_tls.h`, `tui -> device`, `decode -> modbus`, `wasm -> device, endpoint`, `api` at top, and every layer may use `util` and `os`.
  - `net/` must never include `proto/`, `modbus/`, `mqtt/`, or `device/`.
  - `src/main.c` includes only `include/elk.h`.
  - Only `src/os/*` may include OS headers (`<poll.h>`, `<errno.h>`, `<unistd.h>`, `<sys/*>`, Winsock, etc.). Classify errors via `os_error.h`, never `errno`.
- **Vendored code:**
  - `vlib/` is a git submodule—never modify it or silence warnings in it.
  - `third_party/s7/` is trimmed to a reader/printer only—never add evaluation back, and never call `s7_eval*`, `s7_call*`, or `s7_load*` in `src/`.
- **Thread safety:** Public `elk_*` functions taking a context, device, or endpoint start with `LOCK(ctx)` (`src/api/elk_internal.h`). New blocking waits in transports must go through `net_poll()` (which unlocks around `os_wait()`). `elk_stop` and signal handlers never lock.
- **Cross-surface parity:**
  - `include/elk.h` is the sole public C API; protocol-specific calls live in `include/elk_protocols/<protocol>.h` (named `elk_<protocol>_*`), which `elk.h` includes, as it does `include/elk_client.h` (the client calls); `make lib-check` rejects any exported symbol not prefixed with `elk_`.
  - Keep `python/` (`python/elk/_lib.py`, `core.py`, `python/tests/layout.c`, `test_asyncio.py`) in sync with every public API/struct change.
  - Keep `src/decode/` in sync with every function code supported by `src/modbus/pdu.c`.
  - Every config capability needs a C/Python programmatic equivalent (handlers/hooks/options rather than config-text APIs).
  - Use one canonical name per concept (`address` for all network endpoints/remotes/options). Rename keys outright, with no aliases and no migration messages: a removed key is an ordinary `unknown option`.
- **CI path filters:** When adding a top-level file or directory read by the build, add it to both `.github/workflows/ci.yml` and `tools/changes.sh`.

## 3. Coding & Documentation Conventions
- **Style:** Smallest change that solves the task; avoid unnecessary abstraction. Prefer fat structs; inline single-use helpers. No `is_` prefix when clear; prefer enums over `#define` constants and `BITn` (`vlib/bits.h`) for flags.
- **Errors:** Fallible internal functions return `elk_result_t` (or `bool`/`NULL` for single-reason helpers)—never error-message out-parameters. Public fallible `elk_*` functions return `elk_result_t`, with constructors outputting `T** out` as the last parameter (`NULL` on failure).
- **Control flow & tables:** For 3+ sub-conditions, put one per line with the operator at line end (+4 spaces indent). Use `switch` over `if`-chains on one value, with braced cases (`case A: { ... } break;`) and a `default` (`INVALID_CODE_PATH`). Map enums to/from strings via a single designated-initializer table indexed by the enum.
- **Doxygen & Docs (`make docs`, `tools/check_docs.sh`):**
  - Every source file needs `/** @file @brief ... */`; every file, struct, union, enum, and typedef needs a brief. Put full `@param`/`@return` only in the public headers (`include/elk.h`, `include/elk_client.h`, `include/elk_protocols/*.h`).
  - Group forward typedefs after includes (`typedef struct x_t x_t;`) and place the `@brief` directly above `struct x_t {`—never use `typedef struct x_t { ... } x_t;`.
  - Use relative `.md` links between doc pages and full GitHub blob URLs (`https://github.com/BolvicBolvicovic/elk/blob/main/...`) for repo files. Register every new doc page in `docs/site.json`, and remove completed items from `docs/dev/roadmap.md`.

## 4. Build & Verification Commands
- **Fast local iteration:**
  - `make -j$(nproc) dev tests` (`BUILD=dev` `-O0` build + parallel isolated test runner `tools/run_tests.sh`)
  - `./elk-tests -s <suite> -t <test>` or `make tests WHAT=c SUITES=obs`
  - `make tests WHAT=python` / `make tests WHAT=docs` / `make tests WHAT=all` (run `WHAT=all` before pushing); `docs/user/building.md#running-the-tests` explains the scopes
- **Feature & platform matrix (must stay green):**
  - `make WITH_TLS=0 tests`, `make WITH_CONFIG=0 tests`, `make WITH_CONFIG=0 WITH_TLS=0 tests`
  - `for p in profiles/*.scm; do ./elk --check "$p"; done` (both TLS and `WITH_TLS=0`)
  - `tools/win32_check.sh` (`PLATFORM=win32 WITH_TLS=0` cross-build + Wine tests when touching `src/os/`, sockets, tests, or `Makefile`)
  - `make wasm && make wasm-test` (when `emcc` is installed and OS/runtime/playground code changes)
  - `make asan` and `tests/threads.c` under `-fsanitize=thread` (after touching locking)
- **CI-equivalent checks before release/major changes:**
  - `make clean && make -j$(nproc) third_party/s7/s7.o && scan-build --status-bugs --use-cc clang --exclude third_party/s7 -o scan-output make -j$(nproc)`
  - `tools/check_reproducible.sh` (the rules are in `docs/dev/release.md`: `REPRO_FLAGS`, sorted sources, `ar rcsD`, no timestamps/paths, git revision only in `src/main.c`)
  - `make fuzz-run FUZZ_SECONDS=10` (when touching parsers/framers/PDU/HTTP)
- **Writing tests:** Follow "Writing tests" in `docs/dev/architecture.md` (typed `ASSERT_EQ(a, b)` with the computed value first, `ASSERT_MSG`, `ts_free_port`, block-bound `DEFER`). Never weaken tests to fit broken code.