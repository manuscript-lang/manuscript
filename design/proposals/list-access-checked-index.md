# List Reads as a Checked Index plus an Unchecked Read

* Status: **Implemented in this PR** (reviewed by an independent skeptical reviewer; see Evidence)
* Authors: [Chinmay](https://github.com/chinmaymk) (direction), Claude (draft)
* Extends: [mir-op-families.md](mir-op-families.md)

## Summary

- Problem: `list.get` and `list.addr` are checked ops that duplicate what `bounds.chk` plus `list.get.u` / `list.addr.u` already say. `mir_expand` rewrote them into exactly that pair after the optimizer ran, so the same bounds check had two spellings and every pass that cared about list reads listed both.
- Change: lowering emits the pair directly: `len = leaf.len L`, `at = bounds.chk i, len`, then `list.get.u L, at` (or `list.addr.u`). `list.get` and `list.addr` are deleted. MIR goes from 81 to 79 ops.
- Constraint: keep the generated code and the proofs the optimizer already makes. Bounds-check counts per function must equal `main`'s, and run times must stay within noise.

## Motivation

```
before:  %v = list.get %l, %i         ; one checked op, the checks are implicit
after:   %n = leaf.len %l
         %at = bounds.chk %i, %n      ; yields the index, faults if i >=u n
         %v = list.get.u %l, %at
```

- Two ops did one job, so `mir_expand.c` carried a branch (`expand_index_check`) that only existed to split one into the other, and `mir_verify_types.c`, `opt_range*.c`, `opt_fuse.c`, `opt_copyelim.c` and `mir_analysis.c` each listed both forms.
- `bounds.chk` is already the general checked-index op (arrays use it). After this change a list read and an array read are checked the same way.

## Design

- `lower_internal.h` gains `fn_list_at(fn, addr, list, index, ty)`, the single place that spells the pair. Eight lowering sites (`lower_for.c`, `lower_field.c`, `lower_list.c` x5, `lower_stmt.c`) call it instead of emitting `MOP_ListGet` / `MOP_ListAddr`.
- Range pass: the pass had a case for `list.get` that proved the index below the list length. It now has the same case for `bounds.chk`: the length operand is a `leaf.len` of a list, so `rg_index_in_bounds(index, list)` applies unchanged. A proven check becomes a `conv` of the index and the `fault.site` that tests it is edited to the constant false. `simplify` aliases a `conv` to its own type to its operand, so the read is `list.get.u L, i` again and `opt_fuse` still sees the loop counter as the index. `rg_init_squares_and_accesses` records a `bounds.chk` against the list's length class, so a later read of the same index in the same block is still known to be in bounds.
- `opt_splitview` (`split(" ")[0]` becomes `msrt_string_split_first`): matched `list.get L, 0`. It now matches the lowered shape `leaf.len`, `bounds.chk 0`, a fault site ending the block, then `list.get.u` in the next block, with the length used nowhere else. All three are removed; the fault site stays and folds because it now tests the piece.
- `mir_expand`: only `bounds.chk` is expanded (compare, then `msrt_post_index`). The `is_bounds` flag and the per-op branch are gone.
- Verifier: the rules for `list.get` and `list.addr` are removed; `bounds.chk` and the unchecked ops keep theirs.
- `ms build --emit faults` reports `bounds.chk not proved` where it said `list.get not proved`. `cmake/UIntBounds.cmake` now looks for a surviving `bounds.chk` (it matched `list.get` before, and would have passed vacuously after this change).

## Touched components

- `lower/`: `lower_internal.h` (`fn_list_at`), `lower_for.c`, `lower_field.c`, `lower_list.c`, `lower_stmt.c`, and `lower_types.c` (`value_cell` turns a `list.get.u` into the `list.addr.u` of the same list and index).
- `mir/`: `mir_ops.def` (two rows removed), `mir.h` (`mir_op_has_fault_site`), `mir_expand.c`, `mir_verify_types.c`, `mir_analysis.c`.
- `opt/`: `opt_range.c`, `opt_range_eval.c`, `opt_range_prove.c`, `opt_probe.c` (`opt_splitview`), `opt_fuse.c`, `opt_copyelim.c`.
- `emit/` and `emit_cl/`: unchanged; both only ever saw the expanded form.
- Tests: the golden `emit-faults-unguarded` changes in one op name; `cmake/UIntBounds.cmake` and its comment in `cli.cmake`.

## Acceptance cases

- A loop over `0..xs.len` still reads through `list.get.u` with no `bounds.chk` left (`tests/checks/uint-bounds`).
- `row.split(" ")[0]` still becomes one `msrt_string_split_first` call with no list (`status_kind` in `@std/core`).
- A read at an unproved index still calls `msrt_post_index` on fault (`emit-faults-unguarded`).
- With checks off, the read is a bare `list.get.u` (`mir_expand` keeps only the unchecked form).

## Alternatives

- Keep `list.get` and add the range case for `bounds.chk` anyway: two spellings stay, nothing is removed.
- Make `list.get` a family op with the checked/unchecked bit in a kind: `list.get.u` has no fault effect and `list.get` does, so effects differ per member; `mir_op_info` is keyed by op alone.
- Fold the identity `conv` in `simplify` alone: tried first. It aliases the check result to the index before `fault.site` is folded, so sites over block parameters stopped folding and the optimized code got extra branches. The range pass now folds the site itself.

## Risks and checks

- A pass that matched `list.get` and silently stops matching. Found by the IR comparison, not by tests: `opt_splitview` lost `split(...)[0]` (bounds-check counts differed in `listloops`). Fixed above. Every remaining mention was reviewed with `grep MOP_ListGet`, `MOP_ListAddr` (none left).
- `opt_fuse` requires the read index to be the loop counter. An independent review found that a proven check left `conv %counter` between them; the `conv` fold above fixes that, and the fusion of a push loop followed by an index loop was re-checked (no list ops left in its optimized MIR).
- The range pass now relies on the length operand being a `leaf.len`. A `bounds.chk` whose length is anything else is simply not proved (as arrays' always were).

## How the change was checked

- Build `main` in a second worktree and run `ms build X --emit ir --opt` on both builds for seven benchmark programs and 80 `tests/lang` programs; normalize hashes and value numbers, sort, diff.
- The first version of this change lowered correctly and passed `ctest` (85/85), but its IR had extra bounds checks in every benchmark. Tests did not see it because the checks are correct, only redundant. Two causes: the range pass had no `bounds.chk` case, and `opt_splitview` no longer matched. Both are fixed here; the per-function check counts above are the evidence.
- `rg_index_in_bounds` is the one proof used for both forms; no new proof rule was written.

## Open points

- With checks on, `mir_expand` still emits a `conv` of the index after the compare; the LLVM backend prints it as `or i64 %v, 0`, which LLVM folds. Dropping it needs a substitution in the expander.
- The unproved read now branches on the fault site before the read, where `list.get` read first and tested after. Same semantics; block order in the IR differs (visible in `listloops` `k_dot`).
- Cranelift (the Debug backend) runs the same MIR and was not timed. Checked on one program only: a Debug build of an out-of-range list read prints the same fault and exits 134.

## Evidence

- `ctest --preset ci` 85/85, `make conform` (172 command fixtures and the corpus), `lint`, `repo-check` pass.
- Per-function count of `msrt_post_index` / `icmp ult` / `icmp uge` in optimized LLVM IR is equal to `main` on 7 benchmarks (competence 16, datastructures 90, kernels 63, listloops 76, programs 17, strappend 7, web 736). Normalized IR is not byte-identical: remaining differences are `or i64 %v, 0` copies from the expander, block order around unproved reads, value numbering and a few frame sizes (unchecked: which of these cost cycles).
- Run time, median of 11 to 21 alternating runs of the same 6 programs built by `main` and by this branch (`web` runs 4 ms, too short to time): within 5% of each other both ways, and run-to-run noise on this machine is about as large (competence 0.87 to 0.90 s on both; datastructures 0.34 to 0.36 s; kernels 0.96 to 1.1 s; listloops 2.2 s; programs 0.22 to 0.26 s; strappend 0.15 to 0.17 s). A difference smaller than that would not show in these runs.
- Do-nothing case: two ops and their per-pass branches stay.
