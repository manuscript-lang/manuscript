# Wiki

Durable lessons for agents working on Manuscript (`src/`). Read on demand for the surface you touch; update the closest page when you hit a durable decision or failure ([README.md](README.md)).

- **Start with the surface checklist:** [compiler](compiler/compiler-change-checklist.md), [runtime & stdlib](runtime/runtime-and-stdlib-change-checklist.md), or [tooling & docs](tooling-and-docs/tooling-change-checklist.md).
- **Or browse by domain** ([index.yml](index.yml) maps path globs to domains):

| Domain | Covers |
| --- | --- |
| [Language](language/index.md) | Syntax, types, imports, removals, language decisions |
| [Compiler and build](compiler/index.md) | Checking, lowering, MIR, LLVM, Cranelift (`emit_cl`), build, fault sites |
| [Runtime](runtime/index.md) | Cancellation, cleanup, resources, networking, promises, test helpers |
| [Tooling and docs](tooling-and-docs/index.md) | Formatter, LSP, CLI, diagnostics, documentation, site |
| [Repository maintenance](repository/index.md) | Cleanup, CI, releases, Pages, Windows targets |
| [Standard-library design](stdlib-design/index.md) | Stdlib API shape, failure modes, naming, ownership |
| [Testing and conformance](testing-and-conformance/index.md) | Test layers, conformance corpus, fuzzing, fixtures |
| [Benchmarks and performance](benchmarks-and-performance/index.md) | Perf methodology, profiling, benchmark drivers |
