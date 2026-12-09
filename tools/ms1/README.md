# ms1: the experimental self-hosted compiler

ms1 is a Manuscript compiler written in Manuscript. It is **not** the shipping compiler.
The C compiler in [`src/`](../../src/README.md) is the Manuscript compiler (`ms`).

- ms1 is a side project and a large benchmark workload (about 160k lines).
- Compiler, runtime and stdlib work goes to C by default. Port proven ms1 ideas back to C.
- Change this directory only when a task names ms1.
- ms1 has no CMake or Makefile targets and no CI steps; everything to build and check it lives in this directory. Build it with the C `ms` (the shim sources are in [`shim/`](shim); CMake builds them into the build tree under `src/compiler/llvm` and `src/compiler/emit_cl`): `ms build tools/ms1/cli/ms.toml -o <out> --link <libms_llvm_shim.a> --link <libms_cranelift_shim.a>`. Scripts, run by hand from the repository root, are in [`scripts/`](scripts): `ms1.ms` (build ms1 or ms2), `bootstrap.ms` (ms2 == ms3 fixed point), `selfhost-check.ms` (conformance replay against `selfhost-baseline.txt`), `selfhost-bench.ms`, `alloc-check.ms`, `compiler-rules.ms`, and the generators `gen-abi.ms` and `gen-std-exports.ms`. `scripts/ms-bootstrap.lock` pins the Stage 0 release.

Layout: one package per stage (`syntax`, `project`, `hir`, `own`, `mir`, `opt`, `emit`, `emit_cl`, `link`, `tooling`, `lsp`, `cli`, ...), with `cli/ms.toml` as the entry. Tests reach the repository's `tests/` through `../../../tests/...`.
