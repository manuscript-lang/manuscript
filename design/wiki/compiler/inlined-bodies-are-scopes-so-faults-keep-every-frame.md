[Wiki](../index.md) › [Compiler and build](index.md)

# Inlined bodies are MIR scopes, so a fault trace keeps every frame

Verified (2026-12-03): the self-hosted inliner records each inlined body as a `MirScope` (`mir.ms`: name, file, parent, call span; per-instruction `inst_scopes`) and `emit_llvm.ms` writes them as ABI 3 tables (`%MsScopeEntry`, `line_scopes`), which the runtime already reads. With that, `is_call_eligible` no longer refuses a callee that can fault, and a small self-recursive function is copied into its own calls once (`UNROLL_MAX_SIZE` 40, at most two self-calls, no `var` parameter), as C's `il_unrollable` does.

- LLVM does not inline for us, even without `noinline`: the trace tables name call sites by `blockaddress`, and LLVM will not inline a function whose blocks have their address taken (checked with `opt`, labels replaced by null: it inlines). So MIR inlining stays until traces stop using block addresses.
- Cranelift Debug builds skip `optimize_mir`, so no body is inlined there and its ABI 2 tables are right as they are.
- `fib(32)` instructions: C 131 M; before 170 M; with unwinding tests 223 M; with scopes and unroll 113 M.
- Not done: names of inlined values for a debugger (C's `il_add_names`).

Apply when: changing the inliner, the table layout, or what makes a function ineligible.
Evidence: `tests/lang/faults/fault-trace-through-inlined-calls.ms`, `design/proposals/self-hosted-inline-frames.md`.
