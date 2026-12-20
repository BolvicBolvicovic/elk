# Contributing

Small, focused changes are easiest to review.

- [AGENTS.md](AGENTS.md) has the rules: pull requests, hard invariants, coding conventions and the checks to run.
- [Build from source](docs/user/building.md) has the build options and [how the tests run](docs/user/building.md#running-the-tests).
- [Architecture](docs/dev/architecture.md) has the modules and the C coding rules, [Documentation site](docs/dev/docs.md) the documentation rules.
- Clone with `--recurse-submodules` (or run `git submodule update --init`). Do not change `third_party/s7` or `vlib/`; changes to vlib go upstream to BolvicBolvicovic/vlib and the pin is bumped here.
- A pull request describes the problem, the fix and how you checked it, includes focused tests for a bug fix or a behaviour change, and updates the docs when behaviour, config or protocol semantics change.
