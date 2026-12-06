# Changelog

Versions are dates: `2026.12.0` is the first release of December 2026. From that version, block syntax, ownership, `promise` and `wait`, `import` and `export`, the keys of `mn.toml`, `--json` shapes, and diagnostic code numbers are frozen. Diagnostic wording can change; the code keeps its meaning. The list is [what is frozen](documentation/core-language/stability.md).

## 2026.12.0

First public release.

- Install from the [getting started](documentation/learn/getting-started.md) page, or build the development compiler with `make build` (CMake, Ninja, and clang). The binary is `.artifacts/build/ci/src/cli/ms`.
- `mn init`, `mn run`, `mn check`, `mn fmt`, `mn test`, `mn build`, and `mn map` are the commands a new project uses.
- One `ms` binary holds the compiler, standard library, and runtime. `mn build` writes a native executable.
