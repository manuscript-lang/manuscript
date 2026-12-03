# Cancellation unwinding in the self-hosted compiler

## Summary

- Problem: programs built by `ms1` do not leave a function when their task is cancelled, so a cancelled `wait()` is followed by code that reads a result that does not exist (a segfault, #7836).
- Change: after each call that may park, test the task's `unwinding` byte and, when set, close what is live and return, using the ownership facts `ms1` already keeps for `return`.
- Decision requested: approve building it as three small parts (a park analysis, ownership facts per call, a lowering step), not as a port of the C elaboration pass.

## Status

Proposed, 2026-12-03, checked against `584d71b6`. Skeptical review: approve with changes; all five changes are in this text. Direction (Chinmay, via the coordinator): fix #7836 at the root, take `net-close-releases-socket` out of `tests/selfhost-baseline.txt`, and make `ms1` better structured than the C compiler.

## Problem

Measured: `tests/lang/stdlib/net-close-releases-socket.ms` built by `ms1` crashes in 7 of 40 runs and in 0 of 40 when built by C. The crash is in `ReadStream.next` called from `read_one`: a 2 ms timeout cancels the work during `connect(address).wait()`, the runtime sets the task's `unwinding` byte and `wait` returns an empty result, and `ms1` code goes on to `.get()` it.

The C compiler prevents this. After a call that may park or fault it emits `msrt_unwinding()`, and when it is set it runs `msrt_unwinding_pause`, the same closes a `return` runs (`fn_scope_unwind`), `msrt_unwinding_resume`, and returns an undefined value (`src/compiler/lower/lower_unwind.c`). The MIR of `read_one` from C shows each of these; the MIR from `ms1` has none. `ms1` declares the three runtime functions in `compiler/natives/src/native_sigs.ms` and never calls them.

## Detailed design

The rule: a function that calls something that may park or fault tests `unwinding` after that call. When it is set, the function ends as an early `return` would, with the locals live at that call closed, and returns undefined. Its caller tests after its own call, so the unwind reaches the task's entry.

Three parts, each in its own file and each with one job:

1. **Which functions may park** (`compiler/own/src/park.ms`, new). One pass over the HIR call graph gives `may_park[fn]`. Seeds: a call to a native that posts a fault (`msrt_panic`, which returns when the task is unwinding) or whose `NativeSig.domain` can park a task (`promise`, `cancel`, `task`, `time`, `network`, `HTTP`, `WebSocket`, `TLS`, `process`, `pipe`, `terminal`, `filesystem`, `I/O`, `system`), and an indirect or interface call, whose target is unknown. `leaf` is too coarse a seed: only 22 of the 754 natives are leaf, so allocation and string natives would count as parking. Verified: `native_sigs.ms:29` (the field) and a count of the table. It then closes over direct calls (a caller of a function that may park may park), to a fixed point. Result: a `List[Bool]` by function id. This is the whole-program form of what C's `leaf` flags and `opt_unwind_thread.c` achieve by deleting tests after the fact; `ms1` adds only tests the analysis found needed. An indirect or interface call counts as parking, which is wide but sound; every instance of a generic function and every closure answers to the function that holds its source (`compiler/hir/src/func_roots.ms`), so a call to an instance sees the parking found in its source.
2. **What is live at a call** (`compiler/own/src/check.ms`). The ownership checker already records, per `return`, the owned locals that are live or maybe moved (`emit_drops_from`, `check.ms:236`). It records the same set per call node whose callee may park, as `FnOwnFacts.unwind_drops`, keyed by the call's HIR node. The set uses the checker's flow state at that node, so a local moved earlier is not closed twice and a maybe-moved one keeps its drop flag.
3. **The exit** (`compiler/mir/src/lower.ms`, one new function in `compiler/mir/src/lower_unwind.ms`). After a call node with `unwind_drops`, lowering emits `msrt_unwinding()`, then a branch. The exit block runs `pause`; for each recorded site, the statement that closes that resource local (see below) between `msrt_shield_enter` and `msrt_shield_exit`, guarded by the drop flag when the local may have moved; one `MOP_DROP` per site (the same emission `emit_drops_for` uses for a return); `resume`, and `ret` of `MOP_UNDEF` (or `MOP_RES_OK`-shaped undefined for a `Result`, as the fallthrough return does). The other branch continues. `lower_status_call` is handled in the same way, after the status branch.

A resource is closed by HIR statements, not by `MOP_DROP`, and the HIR is built only by the checker. So the checker also makes, for each function, one close statement per local whose type needs a close (`Checker.record_unwind_closes`, `HirModule.unwind_closes`): the statement the end of its scope would run, kept outside the body. Lowering runs the statement of each live site.

The five `msrt_*` functions (`msrt_unwinding`, `_pause`, `_resume`, `msrt_shield_enter`, `_exit`) become `hir.funcs` entries through `Checker.extern_runtime_call` (`check_state.ms`, the mechanism that makes `msrt_panic` a synthetic extern, `synthetic: true`); lowering finds them by name. A program with no parking function never asks for them.

Edge cases:
- Closures and function values: an indirect call is treated as parking, so a closure body that parks is covered. Adapters of function values (see the adapter proposal) forward the call and the test lies in the target.
- Locals not yet defined at the call: the checker's state is `OWN_UNINIT`, so nothing is recorded.
- A drop that itself parks (a `close`): `pause` sets the pending state aside, so a close's own calls do not leave; `resume` restores it, as in C.
- The call's own result: the callee returns undefined when it unwinds, and the exit leaves before the result is bound to a local, so nothing drops it (C's `forget` slots exist because C binds earlier).
<<<<<<< HEAD
- Temporaries: a call result that owns a resource and is only borrowed as a receiver (`run(...).wait()`) goes through a local (`__recv_N`, `check_expr.ms`) that the enclosing scope closes, so the exit closes it too. A call result used as an argument or in a field access still has no owner; the lead thread's drops graph is the place for it.
=======
- Temporaries (a call result used as a receiver, as in `run(...).wait()`) are not closed: C closes them through its scope machinery, and the HIR here does not own them yet. A cancelled command must name such a result in a local to have it closed (`ms1 run` does, for #7841). Stated limit; the general fix is a temporary owner in the HIR.
>>>>>>> origin/main
- Posted faults (C also tests after checked instructions) are out of scope here: this closes #7836, the cancel case. A follow-up covers checks.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/own/src/park.ms` | the park analysis | `own_test`: direct, indirect, mutual recursion, leaf native |
| `compiler/own/src/check.ms`, `facts.ms` | `unwind_drops` per parking call | `own_test`: moved before the call, maybe moved, not yet defined, inside a loop, with `with`, a borrowed view, a `Result` return |
| `compiler/mir/src/lower_unwind.ms` | the test and the exit | MIR text test of a function that waits, in `mir_test` |
| `compiler/hir/src/check_state.ms`, `hir.ms` | register the `msrt_*` functions; `unwind_closes` | HIR test |
| `tests/selfhost-baseline.txt` | remove `net-close-releases-socket` | `make selfhost-check`, 40 runs of the fixture |

## Alternatives considered

- Do nothing: a cancelled task crashes the program (7 of 40 runs on one fixture).
- Port C's elaboration pass and `opt_unwind_thread`: they need MIR scope markers `ms1` does not have, and C deletes most of the tests it emits; computing parking first emits only the needed ones.
- Emit a test after every call and prune later: bigger MIR and a pass `ms1` would add only to remove its own output.

## Stages

1. Park analysis and its test. 2. Facts per call. 3. Lowering, the baseline entry removed, and 40 clean runs of the fixture. Each lands green.

## Open questions

None that change user-visible behavior; the temporary limit above matches what a cancel leaks today.
