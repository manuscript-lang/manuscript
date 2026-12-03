# Stack growth in the self-hosted compiler

* Status: **Proposed** (2026-12-03, checked at `63973610f0`)
* Authors: [Claude](https://claude.ai/code)
* Implementation: the PR that adds this file
* Direction: "the new compiler needs to be better organized and structured than c compiler" (Chinmay, 2026-12-03)

## Summary

- Problem: programs built by the self-hosted compiler overflow the stack on deep recursion in tasks, tests and promises; C's `depth.enter` protocol has no counterpart.
- Change: one MIR pass, `compiler/mir/src/depth.ms`, plus two ops (`stack.low`, `task.grow`) that both backends lower.
- Decision requested: approve the frame-slot variant (below) instead of C's heap block.

## Motivation

- Repro: `promise(() => ok(depth(200000)), options: PromiseOptions(placement: Placement.Here))` with `fn depth(n Int) Int` recursing; the C `ms` prints 200000, the self-hosted build prints `stack overflow` (measured, Release and Debug).
- Fixtures that fail only for this reason today: `lang/stdlib/promise-cancel-grown-stack`, `lang/functions/testrunawayrecursionisafault-1` (Debug).
- C does this in `src/compiler/mir/mir_depth.c` with a heap block and a `<fn>.grow` shim, using MIR ops the self-hosted MIR does not have (pointer values, function addresses, typed load and store, runtime calls).

## Proposed solution

No language change. Every function that can recurse starts with a stack check; below the segment limit it runs itself on a new segment through the runtime's `msrt_task_grow(fn, env)`.

## Detailed design

- **Which functions** (`recursive_funcs`): a function on a call cycle (Tarjan over direct `call`, iterative so the compiler cannot overflow on its own call graph), a self-call, or any function with `call.ind` or `iface.call`. Same rule as C's `mir_depth_mark`.
- **The check**: a new entry block 0 runs `stack.low` (headroom: 8 bytes per value) and branches to the old entry (now block 1) or to a cold grow block. All blocks move up one place so the old entry still precedes the blocks it leads to; the Cranelift emitter walks blocks in order.
- **The grow block**: loads each parameter (`local.addr` for a `var` parameter), builds a frame record, stores it in a fresh local, makes a closure `{<fn>.grow, &local}` with the existing `closure` op, runs `task.grow`, then returns the result field. Nothing drops: the callee owns the moved parameters.
- **The shim** `<fn>.grow(var frame)`: ordinary MIR. It loads the record, reads each field, calls the function and stores the result with `field.set`. A lifted function takes its environment first, so the shim is already `void (*)(void *)`, the type `msrt_task_grow` calls.
- **Frame records** (`frame_struct`): one `MirStruct` per distinct signature (parameter types, `var` flags, result), shared by functions with the same shape; fields of `var` parameters are pointers (`field_is_ptr`). A function with no parameters stores nothing: the shim only writes the result.
- **Ops**: `stack.low a=headroom` is true when `sp < limit + headroom`, where the limit is the word at `(sp & -MS_STACK_REGION) + MS_STACK_REGION - MS_STACK_CELL_LIMIT` (verified in `emit_checked.c`). `task.grow a=closure` calls `msrt_task_grow(fn, env)`. LLVM emits the same IR as C (`llvm.frameaddress`, the empty asm, an `icmp ult`), and declares `msrt_task_grow` `cold`. Cranelift uses `ms_cl_sp`.
- **Cold block**: `MirBlock.cold`; Cranelift calls `ms_cl_cold`.
- **Where it runs**: a stage of every build in `compiler/cli`, after the optimizer and before verification. It is not part of `optimize_mir`: Debug skips the optimizer and still needs it.
- **Edge cases**: `Void` results (no result field), borrowed and `var` parameters, mutual recursion, closures, a main task with the 256 MiB region.

## Fit with the language

- **Memory model:** parameters move bitwise into the record and out again; the grow path runs no drops, so one owner holds each value throughout.
- **Platforms:** the limit word and `msrt_task_grow` are the runtime's, the same on Linux, macOS and Windows.

## Measured benefit

- `fib(42)`, Release, median of 7 runs, one machine: self-hosted before 1.39 s, after 1.63 s (+17%); C 1.08 s with its check, 1.02 s with the check switched off (+6%).
- Why: the check is the same six instructions as C's (mask, load, add, compare, branch), verified in the disassembly of both; `fib` does nothing but call, so each call pays about two cycles. C pays less per run because its optimizer unrolls `fib` into itself and checks about a third as often. Removing the frame slot (a build with no slot at all) and a `sub`-then-compare form of the check gave the same 1.63 s, so neither is the cost; a dynamic slot was slower (2.1 s).
- Stack cost: each checked frame grows by the frame record (16 bytes for `fib`); no measurable time cost.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/mir/src/depth.ms` | the pass | `compiler/mir/src/depth_test.ms` |
| `compiler/mir/src/mir.ms` | `stack.low`, `task.grow`, `MirBlock.cold` | `depth_test.ms` |
| `compiler/emit/src/emit_llvm.ms`, `compiler/emit_cl/src/cl_inst.ms` | lower the two ops | `tests/lang/misc/stack-growth-signatures.ms` |
| `compiler/cli/src/main.ms` | run the stage in every build | conformance run phase |

## Compatibility

Programs gain a check in recursive functions only. Fixtures that overflowed now pass.

## Alternatives considered

- Do nothing: deep recursion in tasks stays a crash, and two fixtures keep failing.
- C's heap block (`msrt_alloc`, `msrt_free`): needs pointer values, typed load and store and runtime calls in MIR, four or more new ops, for a frame that is already dead weight only on the cold path. The slot adds the record's size to every checked frame (it is allocated whether or not the path runs), which the heap block avoids; chosen for far less new MIR surface, and measured above.
- Each backend builds the grow path: the protocol would live twice, which C removed for the same reason.

## Future directions

- Known gap against C, not a choice: the headroom is 8 bytes per op, with no local slot sizes and no by-address call copies, and there is no check for a non-recursive function with a frame over 8 KiB (C's `DP_LARGE_FRAME`) or stub split over 16 KiB. A big local in a checked function can reach the guard page. Next PR: a frame-size estimate in MIR.
- Runtime callbacks (descriptor equality and hash glue) that recurse without a direct call.
