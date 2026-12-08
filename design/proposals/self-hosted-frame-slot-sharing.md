# Share stack slots between copies of big values that are not live together

* Status: **Implemented** (2026-12-07)
* Authors: [Claude](https://claude.ai/code)
* Implementation: `tools/ms1/mir/src/lifetimes.ms` (analysis), `tools/ms1/emit_cl/src/cl_inst.ms` (slot pool)
* Direction: "A 430 KB frame is itself the bug: share slots between values whose lifetimes don't overlap" (coordinator, 2026-12-07).

## Summary

- Problem: a Debug (Cranelift) build copies every `load` of a record or enum into a stack slot of its own, and a field read of a big field the same. `OwnChecker.check_expr` has 263 loads and a 430 KB frame. A frame that large defeats the stack check (the bound was a word per value, now fixed in #8446) and makes deep recursion in the compiler itself overflow.
- Change: a MIR analysis finds where each such value is last read; the backend returns the slot at that point and the next copy of the same size reuses it.
- Measured: `check_expr` 430 KB to 176 KB; the Debug-built compiler no longer overflows building itself; kernels unchanged in speed and checksum.

## Motivation

A backend that holds a record by address needs somewhere for a copy to live. gdb on the compiler's own Debug build shows 499 of 528 slots of a 3.8 KB type come from `LOCAL_LOAD` (the rest mostly from field reads and sret calls). Almost every copy is read once, a few instructions later, by a `field.get`, an enum tag read or a call. LLVM colours stack slots itself; Cranelift does not.

## Detailed design

**Analysis (MIR, shared).** `read_ends(f)` returns, for each instruction with a non-register type, the position in its block after which neither the value nor any view into it is read, or -1. Readers it accepts: `enum.tag`, `res.is_ok`, `is_not_null` (read and keep nothing); `field.get`, `enum.field`, `res.unwrap_*`, `nullable.unwrap` (a result that is itself big is a view into the operand, so its own last read counts); a `local.store` into a local that does not point at the memory it is given; a call argument (a big call result may point into it, so its last read counts too). Any other user, a user in another block, and a terminator give -1, so an unrecognised operation never loses its slot. The walk is memoized and uses `operands_of`, the one operand table.

**Backend (Cranelift).** The function keeps a pool of stack slots by size and alignment. A copy with a position takes a free slot (or makes one) and is held until after that position; the pool is emptied at the end of each block. The slot address is made at each use, because a value made in another block does not reach this one. Copies with -1 take a slot of their own as before.

LLVM ignores the analysis: it already shares allocas.

## Alternatives considered

- Slot sharing in the Cranelift backend only: duplicates liveness logic that other backends and tests could use; the analysis is MIR-level and tested without a backend.
- Borrow the local's memory instead of copying (extend `compute_borrow_loads`): saves the copy, but a call that receives the local's address can write it while the borrowed value is read, which needs alias facts MIR does not have. Tried first; it removed 4 KB of the 430.
- A global colouring by liveness over blocks: more sharing, more complexity; block-local ends covered the loads that dominate.
- Raise the stack size: hides the problem.

## Fit with the language

- **Memory model:** values are still copied at a load; only where the copy lives changes.
- **Platforms:** Cranelift targets (Debug on every platform); no change to Release.

## Testing

- `lifetimes_test.ms`: read by fields only, returned by a terminator, read in another block, read twice.
- `mir_test.ms` in Debug: 11 of 11 (8 overflowed before).
- The Debug-built compiler builds the compiler (it overflowed before).
- Kernels in Debug, old against new: same checksums, speed within noise.
