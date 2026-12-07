# Faults leave by the unwinding exit in the self-hosted compiler

* Status: **Proposed** (2026-12-03, checked at `8952868176`); the cancel half is already built (`ms1-cancel-unwinding.md`, #7855)
* Authors: Claude
* Implementation: in the same change as this text
* Related: `ms1-cancel-unwinding.md`, `self-host-drops.md`

## Summary

- Problem: a fault in a program built by ms1 either ends the process (overflow, index, division: `msrt_fault_*` or post then `msrt_fault_posted`) or lets the code after it run (desugared panics such as `List.truncate(-1)`, which hung). C leaves the function, so a promise that faults gives its waiter an error and the program lives.
- Change: faults take the exit that cancels already take. The test of the `unwinding` byte becomes one inline op; checked instructions post and return from their trap paths; the park analysis counts a function that can fault.
- Decision wanted: approve this on top of #7855, which puts the test and the closes in lowering.

## Motivation

Same program (a promise whose body calls `xs.truncate(-1)`): C gives `waited ok=false`, exit 0. ms1 before this change printed the fault and went on, or hung. Ending the process at the panic (the closed #7848) fixed the hang but would still kill the program for every task, so it is not parity.

## Detailed design

- **Sites and closes** are #7855's: after a call that may park or fault, lowering tests `unwinding`, closes what is live, returns an undefined value.
- **The test is an op.** `MOP_UNWINDING` (`mir.ms`) replaces the call to `msrt_unwinding`. Backends read the byte inline: the stack region's cell holds the header pointer, the byte is at `MS_HDR_UNWINDING`. The address is made once in the entry block of a function that has the op (LLVM: `llvm.frameaddress`, mask, and an empty asm against a Windows x64 miscompile, as C; Cranelift: `sp`). A runtime call per site cost `fib(32)` 223 M instructions against 134.8 M inline.
- **Trap paths return.** Overflow, index and division traps post (`msrt_post_int_overflow` / `_range`, `msrt_post_index`, `msrt_post_div_zero`) and return an undefined value instead of calling the noreturn `msrt_fault_int_*` or ending the process; the post calls are `nomerge` so each keeps its own return address for the fault trace. Cranelift jumps to one cold block per function that returns zeroed values.
- **May-fault seeds** (`tools/ms1/own/src/park.ms`): a function holding a checked operation, a list index, insert or remove, or a string or list builder that can pass its size limit (concat, repeat, replace, split, lower, join, list repeat) counts as one that may fault, and so does every native the table does not mark `leaf`, as in C. Callers of such a function test after the call.
- **Known limit:** the loop counters that lowering adds (`for` over a range) use a checked add that can only overflow after 2^63 iterations; they exit through the same path but a function holding only them is not seeded.
- **Not here:** pruning tests after inlining (`opt_unwind_sites.c`); the fixed-point over calls already limits where tests go.

## Fit with the language

A fault is a value the failing task hands to whoever waits on it; ms1 broke that promise.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/mir` | `MOP_UNWINDING`; lowering emits it | `tests/lang/faults/fault-in-promise-ends-only-that-task.ms` |
| `tools/ms1/own/src/park.ms` | seeds for faults | same |
| `compiler/emit`, `compiler/emit_cl` | inline byte; trap paths post and return | same, Release and Debug; `desugared-panic-ends-main.ms` |

## Compatibility

Programs that faulted in a task now end only that task, as in C. Fault text, trace lines and exit statuses are unchanged.

## Alternatives considered

- End the process at the panic (#7848, closed): right for the main task only.
- A MIR stage that inserts tests everywhere: duplicates #7855's sites and cannot close what is owned.
- Native unwinding tables (landing pads): zero normal-path cost, but Cranelift has none and the runtime's delivery would change.
- Seed only `msrt_panic`: leaves natives that post (slices, list remove) running on.

## Stages

One change: op, trap exits, seeds, fixtures, then the speed gate: `fib(32)` within 3% of C.
