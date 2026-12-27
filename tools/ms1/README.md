# ms1: the experimental self-hosted compiler

ms1 is a Manuscript compiler written in Manuscript. It is **not** the shipping compiler.
The C compiler in [`src/`](../../src/README.md) is the Manuscript compiler (`ms`).

- ms1 is a side project and compact self-hosted compiler (~10k lines in `cli/src/`).
- Compiler, runtime and stdlib work goes to C by default. Port proven ms1 ideas back to C.
- Change this directory only when a task names ms1.
- ms1 has no CMake or Makefile targets and no CI steps; everything to build and check it lives in this directory. Build it with the C `ms` (the shim sources are in [`shim/`](shim); CMake builds them into the build tree under `src/compiler/llvm` and `src/compiler/emit_cl`): `ms build tools/ms1/cli/ms.toml -o <out> --link <libms_llvm_shim.a> --link <libms_cranelift_shim.a>`. Scripts, run by hand from the repository root, are in [`scripts/`](scripts): `ms1.ms` (build ms1 or ms2), `smoke.ms`, `bootstrap.ms`, `selfhost-check.ms`, `selfhost-bench.ms`, `alloc-check.ms`, and `compiler-rules.ms`. `scripts/ms-bootstrap.lock` pins the Stage 0 release.

Layout: single package at `cli/` (`cli/ms.toml`) with one module per compiler stage (`diag`, `lexer`, `ast`, `parser`, `project`, `types`, `check`, `own`, `mir`, `lower`, `opt`, `emit_llvm`, `emit_cl`, `tooling`, `main`) plus the target ABI/linker modules (`abi`, `layout`, `llvm_ffi`, `cl_ffi`, `link`, `glibc_table`, `macho`, `sdk_stubs`). Uses idiomatic Manuscript features (`match` `|` or-patterns, `..`/`..=` integer ranges, `Pool`/`Id`, `UnionFind`, `topo_sort`, `TextScanner`, `TextWriter`).

For a build-and-run smoke check, run `ms run tools/ms1/scripts/smoke.ms` from the
repository root after `cmake --build --preset ci --target dist ms_llvm_shim ms_cranelift_shim`.
It builds `ms1` through the same helper as `ms1.ms`, then uses `ms1` to build and run
`examples/hello` with both LLVM (`--build-type Release`) and Cranelift (`--build-type Debug`),
checking exit status, stdout, and stderr. Keep exactly one distribution archive in
`.artifacts/build/ci/dist` so the scripts select that build. Set `MS_CACHE=off` for a clean
smoke build.
