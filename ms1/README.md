# ms1: the experimental self-hosted compiler

ms1 is a Manuscript compiler written in Manuscript. It is **not** the shipping compiler.
The C compiler in [`src/`](../src/README.md) is the Manuscript compiler (`ms`).

- ms1 is a side project and a large benchmark workload (about 160k lines).
- Compiler, runtime and stdlib work goes to C by default. Port proven ms1 ideas back to C.
- Change this directory only when a task names ms1.
- `make ms1`, `make ms2` and `make bootstrap` (ms1 builds ms2, ms2 builds ms3, byte-identical) keep it building. `cmake --build --preset ci --target selfhost-check` replays the conformance corpus with ms1 (`tests/selfhost-baseline.txt` lists known failures); see `tools/selfhost.ms`.

Layout: one package per stage (`syntax`, `project`, `hir`, `own`, `mir`, `opt`, `emit`, `emit_cl`, `link`, `tooling`, `lsp`, `cli`, ...), with `cli/ms.toml` as the entry. The directory sits at depth one so test paths such as `../../tests/...` keep working.
