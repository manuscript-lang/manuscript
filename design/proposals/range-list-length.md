# List-length facts in range analysis, and a fault byte that drops and unchecked reads leave clear

* Status: **Proposed** (2026-12-07, checked at `origin/main` after #8375)
* Authors: Claude (for Chinmay)
* Implementation: this PR
* Direction: "natural code should be fast without hand-tuning"; no guessed limits (project instructions)

## Summary

- Problem: `for i in 0..xs.length() { t += xs[i] }` keeps its bounds test in ms1. The C compiler
  proves the index in range and drops it (`opt_range_len.c`).
- Change: the range analysis tracks "counter `c` is below `len(L)`" as a fact in its per-block
  state. A list read the facts prove in range loses the `unwinding` test that follows it.
- Decision requested: approve adding relation facts (finite, true/false) beside the intervals in `range.ms`.

## Motivation

- The unwinding test is already the constant false on the in-range path in LLVM (`emit_llvm.ms`), so
  the gain for one loop is in MIR shape, not in the emitted test. The shape is what fusion needs: it
  matches plain loops, and a leftover `unwinding` branch makes the reader's body not a closed
  region.
- Measured: in `closures`, `xs.map(f).filter(g).sum()`, the `sum` reader indexes with `i < len` and
  keeps `v = list.get; u = unwinding; brif u, exit, cont`. Fusion (`fuse.ms`) matches only plain
  loops, so the filter-to-sum stage stays two loops and builds a list: 347M instructions against
  234M C-built (after #8375).
- The same test is in every user loop that indexes a list by a counted index.
- Not a cap, a retry or a per-name case: the fact is derived from the compare the loop already has.

## Detailed design

Facts. A fact is a pseudo-entry in the state, an interval used as a flag: `[1,1]` holds, anything
else (including top) does not. Join and widening already do the right thing: both sides `[1,1]` stay
`[1,1]`; otherwise the entry is no longer `[1,1]`. Two kinds, created by a pre-scan:

- `E(ll, L)`: tracked `Int` local `ll` equals `len(L)`. Created for each `store ll, n` where `n` is
  `LIST_LEN(w)` in the same block and `w` is either `load L`, or the value `v` of an earlier `store
  L, v` in that block. No store to `L` lies between `w`'s definition and the `store ll`. The second
  form is how a list built with `append` (so address-taken) reaches a reader: the reader copies it
  into a fresh local `L`, which never has its address taken.
- `F(c, L)`: tracked `Int` local `c` is below `len(L)`. Created for each `BRIF` on `cmp.lt (load c),
  r` (or `cmp.gt r, (load c)`) where `r` is `LIST_LEN(load L)` in the block, or a load of `ll` with
  an `E(ll, L)`.

A list local `L` qualifies when its address is never taken (`LOCAL_ADDR`, `local_is_ptr`,
`param_is_var`). Every list mutator (`LIST_APPEND`, `CLEAR`, `POP`, `EXTEND`, `SET`, `SORT`,
`REMOVE`, `INSERT`, `SPLICE`, `ELEM_ADDR`) is passed a pointer to the list, which the lowering gets
from `LOCAL_ADDR` (`lower.ms`, the `HK_LIST_*` branches). So the only operations that change a
qualifying `L` are `store L` and `DROP`. The `mir.ms` comments that say `a=local_id` for some of
these are stale.

Transfer, in instruction order:

- `store ll, LIST_LEN(load L)` (pattern above): clear every `E(ll, *)`, set `E(ll, L)`. Any other
  `store x`: clear `E(x, *)` and `F(x, *)`.
- `store L, v` and `DROP` of `L`: clear every fact on `L`. A `store L, v` then sets the alias rule
  above for the next `LIST_LEN(v)`.
- On the then-edge of the `BRIF` above, set `F(c, L)`. The load of `c`, the compare and the branch
  are in one block with no store to `c` after the load (what `refine_load` checks). In the same way,
  no store to `L` lies after the `LIST_LEN`'s list load, and no store to `ll` after its load, so the
  branch compares the length of the list that `L` holds at the end of the block. When `r` is a load
  of `ll`, `E(ll, L)` must hold in the state at the end of the block.

Use. A `LIST_GET(a, b)` is in range when, at that instruction in the final sweep: `a` is a load of
`L` and `b` a load of `c`, both in the instruction's block; `F(c, L)` holds; and `vals[b].lo >= 0`.
A store to `c` or to `L` between the load and the access would have cleared the fact, since the
loads and the access share a block and facts are applied in order.

Rewrite. The lowering emits an index read as `v = list.get; u = unwinding; brif u, exit, cont`. For
a proven read whose next instruction is that `unwinding`, the test becomes the constant false (as
`unwind.ms` does for a test that cannot fire); the branch folder removes it. A read with another
shape is left alone. `range_elide_func` no longer returns early when a function has no checked
arithmetic but has such a read.

Why sound: `F(c, L)` is set only on the then-edge of `c < len(L)` and cleared by every operation
that can change `c` or `len(L)`; `E` the same for `ll`. Joins keep a fact only when it holds on
every incoming edge, and a loop head's retreating edge can only drop it.

Cost: one pseudo-entry per distinct compare of the shape above; the pre-scan is one pass over the
instructions.

## Which instructions leave the fault byte set (`unwind.ms`)

Proving a read in range is not enough: the test after it also reports a pending cancel set by
anything earlier, so it can go only when nothing earlier left the byte set. Two rules in
`may_set_unwinding` were too wide, found by checking the `closures` pipeline (347M
instructions with the facts alone, 234M with these):

- A `DROP` sets the byte only when the dropped type can run code that is not the function's own:
  a closure, a promise, or an interface box (its glue calls the held value's `close`), anywhere
  inside the type (`drop_runs_user_code` in `needs_drop.ms`, a walk over the type graph with a
  visited set). A list of `Int` or a record of plain fields only frees memory. A `close` hook on
  a plain struct is called by an explicit `CALL`, which already counts (`drop_glue.ms`).
- A `LIST_GET` with no `unwinding` right after it is emitted to leave the function at once on a
  fault (`emit_llvm.ms` `next_is_unwind`, `cl_inst.ms` the `i + 1` test), so it never leaves the
  byte set for later. A `for x in xs` loop reads this way. Only a read followed by a test falls
  through with the byte set.
- A read the range analysis proved in range sets nothing.

The table of quiet drop types and the park table travel together as `Unwind`, built once per
module (`unwind_facts`) before inlining; a type made later is not in the table, which means "may set". Range analysis takes it to clear the tests of the reads it proved.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/opt/src/range_iv.ms` | `Frame` carries the pseudo-entries | |
| `tools/ms1/opt/src/unwind.ms`, `tools/ms1/mir/src/needs_drop.ms` | the three rules above, `Unwind` | `tests/lang/faults/`: still faults after the list is cleared in the loop |
| `tools/ms1/opt/src/range.ms` | pre-scan, kills, edge facts, proven reads, rewrite | conform fixtures (`ms1 test compiler/opt` fails on `main` for an unrelated parse error, so no unit test here); the callgrind count of the `closures` pipeline |
| `tests/lang/lists/` | indexed loops run, and an out-of-range index still faults | conform fixtures |

## Alternatives considered

- Symbolic bounds in the interval (`hi = len(L) - 1`): a bigger change to the domain and to every
  join, for one relation.
- Do it in the lowering for `for i in 0..xs.length()`: it misses a `while` loop and an inlined
  stage, which is how the `sum` reader arises.
- Wait for SSA: the pass moves to values with the rest of `range.ms` (only `run_block` and
  `build_frame` change), and the rules above carry over.
- Let fusion accept a body with the test: the fault exit leaves the loop, so the fused loop would
  need the exit's cleanup for two lists. The proof is simpler and also helps any later pass that
  wants plain loops.
- Do nothing: the `closures` gap and every indexed loop keep the test.
