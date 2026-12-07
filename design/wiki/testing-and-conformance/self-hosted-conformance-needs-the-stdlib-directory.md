[Wiki](../index.md) › [Testing and conformance](index.md)

# Replaying the corpus against a self-hosted `ms` needs `MS_STDLIB_DIR`

Verified: `tools/conform-run.ms` starts the binary under test with an empty environment and a temporary working directory, so a self-hosted `ms` built outside an install prefix cannot find `src/stdlib` and every fixture that imports `@std/...` fails with MS2002 "unknown standard module". The failure count then measures the missing library, not the checker.

Apply when: measuring `--phase check` (or any phase) with `MS=<self-hosted ms>`.
Evidence: `tools/conform/observe.ms` (`env: {"MS_UNDER_TEST": ...}`), `tools/ms1/project/src/stdlib.ms` (`find_stdlib_root`).
Verify: point `MS` at a wrapper script that exports `MS_STDLIB_DIR=<repo>/src/stdlib` and `exec`s the binary; `view-resource-field-handed-on` passes, and the failing count drops by about 230.
