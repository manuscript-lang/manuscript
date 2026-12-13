[Wiki](../index.md) › [Repository maintenance](index.md)

# Repository tools are Manuscript programs

Verified: runners, E2E verification, packaging checks, and repo lint live in `tools/*.ms` and run directly with `ms run tools/<name>.ms`, never through CMake wrapper targets or shell/Python scripts. CMake (`CMakeLists.txt`, `cmake/`) owns C compilation, linking, C unit tests (`ctest`), and pre-`ms` bootstrap (`cmake/FetchBundle.cmake`, `cmake/MsSysroot.cmake`, `cmake/MsLld.cmake`). Static toolchain data (`*.lock`, `glibc/*.symbols`, `check-glibc-floor.sh`, `package-skill.sh`) lives in `toolchain/`; archive assembly/verification lives in `packaging/`.

- E2E verification (`tools/e2e-check.ms`, `tools/e2e/`) runs CLI, C-interop, caching, leak, stdlib, and LSP session checks in parallel; CTest runs only fast C unit tests and `third_party_lock`.
- Packaging (`packaging/dist.cmake`) copies `LICENSE` into every binary archive; `--target dist-smoke` (`packaging/smoke.cmake`) checks the extracted binary and license.
- VS Code extension bundling (`extensions/vscode/build.js`) generates `dist/THIRD-PARTY-NOTICES.txt`, tested under `extensions/vscode/tests/`.
- `ms` loads LLVM and Cranelift in-process (`MS_LLVM`, `MS_CRANELIFT`, fetched by `cmake/FetchBundle.cmake` from `toolchain/{llvm,cranelift}-lib.lock`).

Apply when: adding a CI step, Make target, or repository automation.
Evidence: [shared helpers](../../../tools/lib.ms), [Makefile](../../../Makefile), [packaging/dist.cmake](../../../packaging/dist.cmake).
Verify: `ms run tools/e2e-check.ms`, `ms run tools/conform.ms -- suite --enforce`, `ms run tools/repo-check.ms`, and `ms run tools/count-check.ms` pass.
