[Wiki](../index.md) › [Repository maintenance](index.md)

# Repository tools are Manuscript programs

Verified: runners, packaging checks, and repo lint live in `tools/*.ms` and run with `ms run tools/<name>.ms`, not shell or Python scripts. Only pre-`ms` bootstrap/build inputs stay in `cmake/` (`cmake/toolchain/lld.lock`, `cmake/FetchLlvmLib.cmake`, `cmake/FetchCraneliftLib.cmake`). Tools import `tools/lib.ms`, take repo-root relative paths, run directory-changing project steps serially, and return exit status from `main`. Workflow lint (`actionlint`, `shellcheck`) was dropped with the shell scripts.

- Packaging (`cmake/MsPackage.cmake`) copies `LICENSE` into every binary archive; `--target dist-smoke` checks the extracted binary and license.
- VS Code extension bundling (`extensions/vscode/build.js`) generates `dist/THIRD-PARTY-NOTICES.txt`, tested under `extensions/vscode/tests/`.
- `ms` loads LLVM in-process via `libLLVM` (`MS_LLVM`, fetched by CMake `llvm-lib`, `cmake/MsRuntimePackage.cmake`); the old `opt`/`llc` child-process fallback was removed (2026-11-25).

Apply when: adding a CI step, Make target, or repository automation.
Evidence: [shared helpers](../../../tools/lib.ms), [Makefile](../../../Makefile), [MsPackage.cmake](../../../cmake/MsPackage.cmake).
Verify: `ms run tools/conform-run.ms`, `ms run tools/repo-check.ms`, and `ms run tools/count-check.ms` pass.
