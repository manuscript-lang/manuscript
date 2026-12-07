# Inline frames in the self-hosted compiler

* Status: **Proposed** (2026-12-03, checked at `84a1b09978`)
* Authors: [Claude](https://claude.ai/code)
* Implementation: both stages in one change (scopes, tables, gate lifted, self-unroll); measured below
* Direction: "the new compiler needs to be better organized and structured than c compiler" (Chinmay, 2026-12-03); parity with C's scope tables (coordinator, 2026-12-03)

## Summary

- Problem: the self-hosted inliner refuses every callee that calls or does checked arithmetic, because an inlined body would vanish from fault traces; almost nothing inlines.
- Change: MIR records inlined bodies as scopes, both backends emit them as ABI 3 scope tables (as C does), then the gate goes.
- Decision requested: approve this as the working design now, since it matches C and closes the `fib` gap; letting LLVM do the inlining instead is an open alternative (below) that needs a larger change first.

## Motivation

- `is_call_eligible` (`tools/ms1/opt/src/inline.ms`) returns false when `preserve_frames` and `callee_can_fault(callee)`. `preserve_frames` is `not module.source_files.is_empty()`, which is true in every build. `callee_can_fault` is true for any `call`, `call.ind`, `iface.call`, checked arithmetic, indexing, `Result` unwrap and more (measured: read from the source, no callee that does any of these inlines).
- Measured: `fib(42)`, Release, median of 7: self-hosted 1.39 s; C 1.02 s with its stack check off. C unrolls `fib` into itself once (`opt_inline.c`, `il_unrollable`); the self-hosted pass cannot, since `fib` calls and adds with overflow checks.
- Both backends write ABI 2 tables (`emit_llvm.ms`: `i32 2` and null scopes; `cl_tables.ms`: `TABLE_ABI_VERSION := 2`). The runtime already reads ABI 3 (`src/runtime/core/frames.h`: `MsScopeEntry`, `line_scopes`).

## Detailed design

- **MIR** (`tools/ms1/mir/src/mir.ms`):
  - `MirScope { name String, file UInt32, parent UInt32, call Span }`: a callee body inlined into a function, called at `call` inside scope `parent` (0 is the function itself, else one plus an index). C stores a line number; a span lets the backend that has the line tables resolve it.
  - `MirFunc.scopes List[MirScope]` and `MirFunc.inst_scopes List[UInt32]`, parallel to `ops` but only as long as the last instruction that has a scope. A missing entry is scope 0, so passes that append ops without knowing about scopes stay correct.
  - `scope_of(f, id)` is the one reader.
- **Inliner**: `inline_call_at` makes a scope for the callee at the call site (parent: the scope of the call instruction) and appends the callee's own scopes with their numbers shifted by the caller's count plus one. A copied instruction in the callee's body (scope 0) gets the new scope; one in a nested scope k gets its shifted number, and each shifted parent 0 becomes the new scope (C's `il_map_loc`). An instruction with no source position takes the call's span. The scope name is the display name (`display_fn_name`), as in the function table. `verify.ms` checks every scope number is in range and every parent comes first.
- **Tables, LLVM** (`emit_llvm.ms`, `DebugMeta`): one module-wide `scope_entries` list. A function adds its scopes after a base offset; a line entry for an instruction in scope s (1-based) gets `base + s` in a parallel `line_scopes` array, and 0 for the function itself. The runtime sorts lines by address, so entries need no order. The header becomes `i32 3` with `line_scopes`, `scopes`, `scope_count` in the slots that are `null, null, 0` today. The entry's line is the callee's own line.
- **Tables, Cranelift**: not in this change. Debug builds skip the optimizer (`tools/ms1/cli/src/main.ms`), so no inlined body, and no scope, can reach Cranelift; its ABI 2 tables stay correct. If Debug ever inlines, `cl_tables.ms` writes ABI 3 as C does (`cl_tables.c`: the scope travels in the `srcloc` column, module-wide, with a body scope per function that maps back to 0).
- **Gate**: after both backends write scopes, remove the `preserve_frames and callee_can_fault` test from `is_call_eligible`. Fault traces must be unchanged: the fixtures that record `expect-stderr` frames are the check.
- **Self-unroll** (after the gate): a small function with one or two direct self-calls (at most 40 instructions, no `var` parameter) is copied into those calls once, as C does (`IL_SELF_UNROLL_MAX_SIZE`, `il_unrollable`). Done by `inline_call_at` with a clone of the function as callee; each copy gets its own scope, so a trace still shows every level.
- **Not here**: DWARF `inlinedAt` and the named values a debugger shows for an inlined body (C's `il_add_names`; both are debugger and profiler features, a separate change since the tables serve fault traces), and any change of the two backends' layouts.
- **Edge cases**: a callee that already contains scopes (inlined bottom-up), a call in a scope (nested), an instruction a later pass created (scope 0, the function itself), a function inlined twice into one caller (two scopes, same name).

## Fit with the language

- **Memory model:** no change; scopes are metadata.
- **Platforms:** the table layout is the runtime's, shared by Linux, macOS and Windows.

## Measured benefit

`fib(32)`, instructions run (callgrind, Release, same machine): C 131.5 M; self-hosted before 169.8 M, with the unwinding test after each call 222.7 M, with scopes and self-unroll 113.4 M. The fault trace of a recursive overflow (`rec.ms`, six levels) is byte-identical before and after, including the repeated-frame line; `trace.ms` still shows `add`, `mid` and `main` with `add` and `mid` inlined.

## Why not let LLVM inline

The question was raised: LLVM inlines for free, so why does ms1 inline in MIR? Measured, not assumed:

- Every function carries `noinline` (`emit_func_with_dbg`), as in C. Removing it did not change the output: LLVM still kept `mid` and `add` as calls.
- The cause is the fault-trace tables. They name each call site by `blockaddress(@fn, %label)`, and LLVM does not inline a function whose blocks have their address taken. The same IR with those entries replaced by null is inlined by `opt -passes='default<O3>'` (checked with LLVM 18: `main` calls `mid` with the labels, not without).
- So LLVM can inline only if the traces stop depending on block addresses: either read LLVM's own inline information (DWARF `inlinedAt`) at fault time, which needs a debug-info reader in the runtime on Linux, macOS and Windows, or put call-site markers in the code and lose the caller of an inlined call. That is a separate, larger change. It would also not help Cranelift, which does not inline and whose Debug builds skip MIR optimization, so the Cranelift tables stay as they are.
- Until that exists, the MIR inliner is the only one that works, and it needs scopes to keep traces. The two are not duplicated work: if the debug-info route lands, the MIR inliner and scopes are removed in the same change.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/mir/src/mir.ms` | `MirScope`, `scopes`, `inst_scopes`, `scope_of` | `tests/lang/faults/fault-trace-through-inlined-calls.ms` (the `mir`, `opt` and `emit` unit-test files do not run in the self-hosted build today) |
| `tools/ms1/opt/src/inline.ms` | record scopes; later drop the gate; self-unroll | the same fixture, recursion unrolled |
| `tools/ms1/emit/src/emit_llvm.ms` | ABI 3 tables | the same fixture; every run-phase fixture with a trace |
| `tools/ms1/mir/src/verify.ms` | scope checks | the same fixture |

## Compatibility

Code changes (more inlining), traces must not; any trace that changes is a bug.

## Alternatives considered

- Let LLVM inline now: blocked by the `blockaddress` tables as measured above.
- Do nothing: the inliner stays unable to inline most of a program; kernels stay slower than C.
- Keep the gate but allow a callee with only checked arithmetic: still drops frames, and fixes a name rather than the cause.
- Drop inlined frames from traces: breaks parity with C's recorded fixtures.
- Scope numbers module-wide in MIR instead of per function: needs a module pass after every inlining; per-function scopes shift only at emission.

## Stages

1. Scopes in MIR, the inliner records them, LLVM writes ABI 3, the gate is lifted. These cannot be split: while the gate is on, no callee with a call site inlines, so no table entry would carry a scope and nothing could be tested. Gate: every run-phase fixture with a trace passes as before; kernels timed.
2. Self-unroll. Gate: `fib` against C.
