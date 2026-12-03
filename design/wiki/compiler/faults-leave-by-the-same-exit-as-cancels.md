[Wiki](../index.md) › [Compiler and build](index.md)

# A fault leaves by the same exit as a cancel, tested by an inline op

Verified (2026-12-03): in the self-hosted compiler a posted fault does not end the process. The function returns an undefined value and each caller leaves in turn (`after_call` in `lower.ms`, from #7855), so `promise.wait()` reports an error and the program lives, as in C.

- The test is `MOP_UNWINDING`, not a call to `msrt_unwinding`: one load of the byte through the stack cell, the address made once in the entry block. A call per site made `fib(32)` 223 M instructions; the op makes it 134.8 M (C 131.5 M).
- Trap paths of checked ops post and return (LLVM `ret T zeroinitializer`; Cranelift jumps to a cold block that returns zeros). The post calls are `nomerge`; without it LLVM merges two traps and a fault line points at the wrong place.
- `park.ms` seeds a function that holds a checked op, a list index, or a string or list builder that can pass its size limit (concat, repeat, replace, split, lower, join, list repeat), and every native not marked `leaf`, so callers test after them. Ending the process after `msrt_panic` (#7848) was a stop-gap and was closed.
- Limit: a function holding only the checked add of a `for` loop counter is not seeded (it cannot overflow in reachable time); list append and extend post only on a size_t overflow, which allocation failure reaches first.

Apply when: adding an op that can fault, changing how a function returns, or touching `park.ms`.
Evidence: `tests/lang/faults/fault-in-promise-ends-only-that-task.ms`, `design/proposals/self-hosted-unwinding.md`.
