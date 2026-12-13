[Wiki](../index.md) › [Benchmarks and performance](index.md)

# Keep loop exits separate so LLVM can unroll

A search loop (`for x in xs { if x == t { return true } }`) called through a wrapper or `any`, and whose result is added to a counter, ran 2.5x slower than the same loop called directly in ReleaseFast (52 ms against 22 ms for 2M calls over 64 elements). Checked builds were fine.

Cause: LLVM's late SimplifyCFG folded the loop's two exits (found, and end of list) into one `or` exit because both reached the same block. That exit has no exact trip count, so runtime unrolling never ran. The same loop called directly kept two exits and unrolled 4x.

Fix: `-simplifycfg-branch-fold-threshold=0` in `acquire_options` (`src/compiler/llvm/llvm_inproc.c`). With the option, callgrind instruction counts of the suite programs and guards stayed within 1% in Release and ReleaseFast. `-bonus-inst-threshold=0` also fixed it but moved `http-request` by +1%. Guard: `guard-wrapped-loop` in `bench/perf/counts.txt` (built ReleaseFast; 113M instructions, 152M without the fix). Reproduce with the pinned LLVM 23 (`ms build --emit ir --opt` output through `LLVMRunPasses`), not the system `opt`, which is a different version. Debug builds were not measured. The repro was 2M calls over a 64-element list; the guard is a smaller mix of direct, wrapped and `any` calls.
