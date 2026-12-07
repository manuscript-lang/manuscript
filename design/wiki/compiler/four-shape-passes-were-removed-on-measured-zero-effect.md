[Wiki](../index.md) › [Compiler and build](index.md)

# Four shape passes were removed on measured zero effect

Verified (2026-12-07): `twins`, `ifconv`, `opt_thread` and `opt_copyelim_takes` are deleted. Evidence is in the pass-ablation paragraph of `design/proposals/c-compiler-line-budgets.md`.

- The method to reuse for any pass: screen by binary hash with the pass off (`MS_CACHE=off MS_OPT_OFF=<step>`, an unknown step name is a silent no-op), then compare exact callgrind instruction counts only on the programs whose binary changed, then build ms1 with the pass off and count its instructions on a fixed input.
- A pass added for a branch-misprediction win is not covered by instruction counts. Time the motivating shape too, and check whether the binary even differs (it did not here).
- Tool scripts under `bench/perf/tools` that spawn builds give meaningless callgrind counts; leave them out.
- The behavior tests the passes came with (`tests/lang/misc/twin-arms.ms`, `ifconv-checked-arms.ms`, `tests/lang/try-result/thread-known-result.ms`) stay as ordinary regression tests.
