[Wiki](../index.md) › [Compiler and build](index.md)

# Self-hosted checks read shared data instead of copying it

Verified (ms1, `ms1 check tools/repo-check.ms`, 2026-12-03): 220 ms fell to about 70 ms (C `ms`: 34 ms) after four fixes; callgrind showed each one as a copy, not as work.

- A module's names are one `ModuleScope` built once (`tools/ms1/hir/src/check_state.ms`); checking a module picks its scope. Cloning the program-wide method map per module switch was 676 clones of thousands of strings.
- `ms check` loads and checks the input once and hands the `CheckedInput` (with its graph) to the types and lint steps; lint used to check it twice more.
- Per-declaration helpers take the file's `SourceLines`, split once. Splitting the source per declaration is quadratic (`declared_effects` was 1,600 calls).
- `String.to_bytes()` copies; read-only code uses `view_bytes()`, and `s.length()` already counts bytes.

Apply when: adding a pass or helper in `compiler/` that runs per module, per declaration or per token.
Evidence: `tools/ms1/scripts/selfhost-bench.ms` (`--workload check-tool`), `valgrind --tool=callgrind` on `ms1 check`.
Verify: `ms1 check tools/repo-check.ms` stays within about 2x of the C `ms`; a memcpy-heavy callgrind profile means a copy crept back.
