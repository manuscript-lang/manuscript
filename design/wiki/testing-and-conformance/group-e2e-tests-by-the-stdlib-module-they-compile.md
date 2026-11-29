[Wiki](../index.md) › [Testing and conformance](index.md)

# Group e2e tests by the standard-library module they compile

Verified: `conform-release` (nightly) compiles each fixture in Release, and LLVM spends ~6 s compiling a large module like `@std/data/yaml.ms` (`MS_TIMINGS=1`) once per fixture (PR CI runs `make conform` in Debug). Merging small regressions per stdlib module into one fixture cuts redundant compilation (renaming clashing helpers per section).

Apply when: adding a fixture under `tests/lang/stdlib`, or when `make conform` / `make conform-release` slows down.
Evidence: [yaml regressions](../../../tests/lang/stdlib/yaml-regressions.ms), [conform runner](../../../tools/conform-run.ms) (prints slowest fixtures).
Verify: slowest-fixtures output from `ms run tools/conform-run.ms` shows no module compiled by many small fixtures.
