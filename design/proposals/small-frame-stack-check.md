# Small-frame stack check without the add

* Status: **Proposed** (2026-12-03, checked at `origin/main`)
* Authors: [Claude](https://claude.ai/code)
* Implementation: not started; a measured prototype comes first (see Decision requested)
* Direction: "as fast as C" and "better organized than the C compiler" (Chinmay)

## Summary

- Problem: every checked call pays four stack-check instructions (mask, load limit, add frame bytes, compare); `fib` does nothing else, so the check is a large share of its cost.
- Change: the runtime stores each stack's limit already raised by a fixed guard gap; a frame up to the guard compares `sp` against that word alone, with no add.
- Decision requested: approve a prototype in the LLVM emitter only, to be kept only if it pays (rule below).

## Motivation

- `fib(40)` in the self-hosted build executes about 1.8x clang's instructions: stack check, saved registers and overflow checks (callgrind, instruction counts).
- Today's check (`emit_stack_region`, `MOP_STACK_LOW`): `lim = load(frame & -REGION + 8); fault when sp < lim + frame_bytes`. The add exists because each function checks its own frame size.
- C `ms` emits the same four instructions, so this would put the self-hosted build ahead of C, not only level with it.

## Proposed solution

No language change.

- The region cell keeps two words: `limit` (the true end) and `soft` = `limit + GUARD`. Growth, fault reports and `msrt_task_grow` keep using `limit`.
- A function whose frame bound (`frame.ms`) is at most `GUARD` checks `sp < soft`: load, compare, branch.
- A larger frame keeps today's check against `limit + bytes`.
- `GUARD` is a small constant (proposed 512 bytes, to cover most leaf-sized frames; measured in the prototype).

## Detailed design

- **Safety argument.** When `sp >= soft`, at least `GUARD` bytes remain above `limit`. A small frame needs at most `bound <= GUARD`, so it fits. When `sp < soft` the function takes the grow path, exactly as today (it may grow a little early, never late).
- **Callee frames below the check.** Today the check already covers only the function's own frame; a leaf call's frame is checked by the leaf. The guard changes nothing about that.
- **Runtime.** `src/runtime` writes `soft` when it creates a region (main, tasks, grown segments); `MS_STACK_CELL_LIMIT` gets a neighbour `MS_STACK_CELL_SOFT`. The ABI table version bumps; a build links one runtime, so no mixed-version case.
- **Emitters.** `emit_llvm.ms` `MOP_STACK_LOW` and Cranelift `cl_inst.ms` pick the form from the op's headroom operand; C `ms` (`emit_checked.c`, `cl_checked.c`) gets the same two-line change so both compilers agree.
- **Debug (Cranelift).** Same form; Debug skips the optimizer but not the check.

## Fit with the language

- **Memory model:** none; no values move.
- **Platforms:** the cell layout is the runtime's on Linux, macOS and Windows alike; Windows needs the same word, written by the same region setup.
- **Headroom contract:** `GUARD` becomes part of the runtime ABI. Any code that checks a frame larger than `GUARD` against `soft` would be unsound, so the emitters must compare the frame bound to `GUARD`, not to a literal.

## Measured benefit

Not measured yet. What is known:

- An earlier experiment on this check (`design/proposals/self-hosted-stack-growth.md`, Measured benefit) found a `sub`-then-compare form gave the same 1.63 s on `fib(42)`, so shaving instructions from the check did not move wall time there.
- Instruction count is the first gate (callgrind on `fib`, `tak`, `ackermann`); wall time over 7 runs is the second.
- Rule: keep the change only if instructions drop by at least one per checked call and `fib(42)` improves by at least 3% in the median. Otherwise record the result in the wiki and close this proposal as not planned.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/runtime/` region setup | write `soft` | runtime stack tests |
| `src/abi/` cell offsets | `MS_STACK_CELL_SOFT`, version bump | ABI check in `ctest` |
| `compiler/emit/src/emit_llvm.ms`, `compiler/emit_cl/src/cl_inst.ms` | pick check form | `tests/lang/functions/` deep recursion fixtures |
| `src/compiler/emit/emit_checked.c`, `src/compiler/emit_cl/cl_checked.c` | same form in C `ms` | conformance run |

## Compatibility

Recursion depth drops by at most `GUARD` bytes per stack (a few frames). Programs near the limit grow one frame earlier; no output changes.

## Alternatives considered

- Do nothing: the evidence above says wall time may not move; this is the real default if the prototype misses its rule.
- Keep the add but fold it into addressing (`lea` + `cmp`): the compiler already does this where it can; the load of `limit` stays on the critical path either way.
- Hardware guard page and signal handler: no per-call check at all, but growing a stack onto a new segment (tasks, promises) needs a precise check; C's protocol and every Windows target rely on the explicit check.
- Check once per loop-free call tree (interprocedural bound): a larger pass with its own proof burden; revisit only if the one-word check pays.

## Future directions

- Skip the check in a function whose callees are all leaves with known bounds, by summing the bound.
