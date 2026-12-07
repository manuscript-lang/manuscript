# Generated sorts for a known comparator in the self-hosted compiler

* Status: **Stage 1 implemented** (2026-12-03); stage 2 waits for `self-host-llvm-inlining.md`. Follows C `ms` (`src/compiler/opt/opt_sortgen*.c`); no language change.
* Authors: [Claude](https://claude.ai/code)
* Implementation: the PR that adds this file
* Supersedes / Extracted from: follows `self-hosted-known-closures.md`; algorithm from `opt_sortgen_drift.c`

## Summary

- Problem: `List.sorted(compare)` and `List.sort(compare)` in ms1 call the runtime merge sort, which calls the comparator through a thunk and a closure pointer once per comparison. `bench/perf/suite/sortrecords` (1M records) runs in 387 ms against 223 ms for C `ms`.
- Change: when the comparator is a closure the module knows, replace the call by a sort generated for it: a stable driftsort written as MIR that calls the comparator directly, so the backend inlines it into the sort loops.
- Decision requested: approve the port of C's pass, and the new raw-slot ops it needs.

## Motivation

Instruction counts for 1M records (callgrind): C `ms` 1.42 G, ms1 3.27 G. The sort part is 0.82 G in C `ms` (`sort.part.closure`, `sort.ins.closure`, the comparator inlined) and about 1.75 G in ms1: `merge_halves` 815 M, the `.sortcmp` thunk 288 M, the lambda 230 M, `memcpy` 215 M, `ms_unwinding` 134 M. The thunk, the closure call and the unwinding tests are the cost of not knowing the comparator; the merge sort also does more moves than C's quicksort on random data.

Today `ms1` already has the other half: `specialise_closure_args` gives a known closure passed to a function its own copy. The sort is the one higher-order operation that leaves for the runtime, so no copy exists to specialise.

## What changed after measuring

Stage 1 is written as LLVM IR in `tools/ms1/emit/src/emit_sort.ms`, not as MIR: the runtime's own merge sort (same steps, same comparison order) for one element type and one comparator, called directly. It needs no new MIR ops. Cranelift keeps the runtime sort (Debug only). Result on 1M records: 3.27 G to 2.24 G instructions, wall 347 to 323 ms against 215 ms for C `ms`. The comparator still is not inlined: its blocks have their address taken for the trace tables, so LLVM refuses, and C gets inlining from its MIR inliner and scopes. Stage 2 (inline the comparator, then quicksort for random data) therefore waits for `self-host-llvm-inlining.md`.

## Proposed solution

- A new pass `tools/ms1/opt/src/sortgen.ms` runs after inlining, beside `specialize_int_sorts`. For each `MOP_LIST_SORT_CMP` whose closure is built in the same function (the case `closure.ms` already finds), it builds, once per comparator function, a driftsort: `ins`, `run_merge`, `part`, `pivot`, `quick`, `merge sort` fallback and `top`, as MIR functions named `sort.<part>.<comparator>`. The call site then calls `top`.
- The algorithm is C's, so its behaviour is known: natural runs are found (descending ones reversed), neighbouring runs merge in a tree split near the middle, an unsorted stretch gets a stable quicksort that partitions through a scratch list, an element equal to its pivot ancestor gets its own partition, and recursion deeper than 2 log n falls back to merge sort. Stable, as the runtime's is.
- Elements move as bits. The scratch list owns nothing, so a comparator that faults leaves scratch, not a second owner, in a partial state. Owned elements (strings, records) sort in a shadow list that is committed back when the sort ends, as C does.
- The recognisers in `sort_order.ms` (plain `Int` order, `a - b`) stay first: they pick the runtime's integer sort.

## Detailed design

- **New ops** (both backends; today only `MOP_LIST_ELEM_ADDR` and `MOP_PTR_STORE` exist): `MOP_PTR_LOAD` (load a value of type `ty` from a pointer), an unchecked element address (no bounds test; the sort proves its indexes), and a scratch list that owns nothing and is freed without dropping elements. LLVM: a `getelementptr` and `load`; Cranelift: `load` at the address.
- **Builder.** MIR in ms1 is locals plus blocks, so the sort bodies are written with a small emitter (`sd_loop`, `sd_if`, `sd_var` as helpers on `MirFunc`), one helper per C `sd_*` function. They are split over files under the 1000-line lint cap.
- **Comparator call.** `sd_less(env, x, y)` calls the comparator's lifted body with the closure environment by address. A comparator that captures stays a call; one that does not inlines.
- **Stack and unwinding.** Generated functions that recurse (`quick`, `pivot`) keep their stack-check, so they are not inlined into callers (the C pass hit a 75 s to 290 s build when they were; the pass marks them as call-cycle members).
- **Fault traces.** A fault inside the comparator shows the comparator and the sort function, as in C; `display_fn_name` maps `sort.*.<name>` to the comparator's name.

## Alternatives considered

- **Specialise only the thunk** (C's `ic_specialized_thunk`). It removes the thunk, closure call and unwinding tests, about 0.65 G of 1.75 G, but the runtime merge sort still runs through a pointer and moves more data. It does not reach C `ms`.
- **Write the sort in Manuscript in the standard library.** `specialise_closure_args` would specialise it for free, but moving elements as bits needs unsafe slots in the language, and sorting an index list instead costs a cache miss per comparison. Both are worse than a compiler-owned sort.
- **Do nothing.** sortrecords and wordfreq stay about 1.7 to 2x C `ms`.

## Testing

- Unit tests in `compiler/opt` for the recogniser and the generated function shapes.
- `tests/lang` fixtures: stability with equal keys, descending runs, many equal keys, one element, empty, owned elements (strings, records), a comparator that captures, a comparator that faults (no double drop).
- Both backends; the 20k-record case in `sort-driftsort-shapes.ms` as the time guard.
- Measure `sortrecords` and `wordfreq` against C `ms` with callgrind and median-of-7 wall time, and add a dated section to `bench/perf/results.md`.
