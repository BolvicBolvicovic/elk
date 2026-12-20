# Contributing

Small, focused changes are easiest to review.

## Before you start

- Read [AGENTS.md](AGENTS.md) for build commands, verification, architecture notes, and coding constraints.
- Keep changes consistent with the surrounding code and project scope.

## Development checks

Run the checks relevant to your change:

```bash
make
make tests
for p in profiles/*.scm; do ./elk --check "$p"; done
make asan
```

How the tests run (scopes, `WHAT`, `SUITES`, the parallel runner, ASan, fuzzing, interoperability) is described in
[Running the tests](docs/user/building.md#running-the-tests); the build options (compiler, `BUILD`, `WITH_TLS`,
`WITH_CONFIG`) are in [Build from source](docs/user/building.md).

## Coding rules

- Follow the constraints in [AGENTS.md](AGENTS.md): plain C (gnu11), Linux-only assumptions where already present, no `malloc/free/new/delete` in project code, and vlib arenas for project allocations.
- Do not style-fix or "clean up" `third_party/s7` (a trimmed copy of the s7 reader, see the notice at the top of `s7.h`) or the `vlib/` submodule. Clone with `--recurse-submodules` (or run `git submodule update --init`); changes to vlib go upstream as pull requests to BolvicBolvicovic/vlib, then the submodule pin is bumped here.
- Add comments only where logic is non-obvious or a constraint is easy to miss.
- When behavior/config/protocol semantics change, update the relevant docs.

## Pull requests

- Describe the problem, the chosen fix, and how you verified it.
- Include focused tests when fixing a bug or changing behavior.
