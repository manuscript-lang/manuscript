# A checked list access leaves for its unwinding exit when it faults

* Status: **Proposed** (2026-12-07, checked at `main` after #8357; skeptical review: pending)
* Authors: Claude (for Chinmay)
* Implementation: not yet implemented
* Direction: "Natural code should be fast without hand-tuning" (project instructions); the coordinator asked for the unwinding-flag read to be explicit and the fault-post calls to get accurate memory attributes. This design reaches the same goal with neither.

## Summary

- Problem: after an out-of-range index the LLVM code falls back into the loop body, so LLVM assumes the fault-posting call can change any memory and reloads list headers and struct fields on every iteration.
- Change: the fault path branches straight to the exit the unwinding test would take; the in-range path has no test.
- Decision requested: approve; no language or behavior change.

## Motivation

- Measured (this machine, Release, LLVM): matmul 400 0.29 s against 0.15 to 0.20 s from the C-built compiler; life 240M instructions against 80M; nbody 1.4x slower.
- Cause, from the machine code: `list.get` is followed by `unwinding` and a branch to the exit that closes locals. `emit_llvm.ms` lowered the fault path as `call @msrt_post_index; br done` and `done` continued into the loop, so the call (no memory attributes) sits on a path back to the loop. Every list header, `g.width`, `g.cells` is reloaded after it.
- The arithmetic faults (`msrt_post_int_overflow`, `post_div_zero`) end in `ret` and cost nothing: the call leads nowhere.

## Detailed design

- MIR is unchanged: `v = list.get a, i; u = unwinding; brif u, exit, cont`, where `u` is the last instruction of its block.
- `emit_llvm.ms` finds that shape (`unwind_exit_after`). For `MOP_LIST_GET` and `MOP_LIST_SET` the fault path is `call @msrt_post_index; br label %bb<exit>`. The in-range path continues. The `unwinding` instruction becomes the constant false (`icmp ne i8 0, 0`) and LLVM folds the branch.
- Why it is right: `msrt_post_index` sets the task's unwinding byte, so the test that follows a fault is always true; on the in-range path nothing set the byte since the previous test (that is what `prune_unwind_tests` already assumes when it folds tests with no parking call before them).
- The exit block only reads locals (slots), never the access's result, so it may be reached from a block where `%v<id>` is undefined. LLVM IR has no phis between MIR blocks here (locals are allocas), so the added predecessor needs no other change.
- If the shape is not found (the test is not last, or its branch reads another value), the previous emission stays: fall through with the byte read on the fault path only.
- Cranelift (Debug) already has a separate fault path and is not changed.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/emit/src/emit_llvm.ms` | `unwind_exit_after`; direct branch for list get/set | existing fault fixtures `tests/lang/lists/bounds-fault-*`, `index-from-the-end-at-run-time`; `ms1` build and replay |

## Alternatives considered

- Make the flag read a call and give `msrt_post_*` `memory(inaccessiblemem: readwrite)`: changes every fault-post declaration, adds a call on the cold path, and trusts LLVM's reasoning about the flag; the direct branch removes the edge instead of describing it.
- Do nothing: a bounds-checked loop stays 1.5x to 3x slower than the C-built compiler.

## Open questions

- `MOP_STR_SCALAR_AT` has a similar fall-through; not measured here, left for a follow-up.
