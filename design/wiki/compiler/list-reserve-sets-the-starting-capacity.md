# `List[T](reserve: n)` sets the starting capacity

The checker kept the hint on `HK_LIST_NEW` but MIR lowering dropped it, so `dispatch`'s `generics` section grew a 20M-item list by doubling (1.7x C when the allocator could not remap; the in-tree heap extends in place, see the benchmarks page on large lists).

- Lowering emits `MOP_LIST_NEW_CAP` (a = the unwrapped hint) instead of `MOP_LIST_NEW`; no hint keeps `MOP_LIST_NEW`.
- Both backends clamp as C's `construct` does: below 0 reserves nothing, past 2^27 items is capped (the list grows on demand), then call `ms_list_reserve` on a zeroed list (LLVM: `llvm.smax`/`llvm.smin`; Cranelift: `smax`/`smin`).
- `dispatch` generics: 0.186 s to 0.108 s (C 0.125 s). Fixtures: `tests/lang/lists/list-reserve-*.ms`.
- Maps and sets ignore the hint, as in C.
