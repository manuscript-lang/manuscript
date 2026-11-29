[Wiki](../index.md) › [Benchmarks and performance](index.md)

# A win needs a baseline comparison, not just a smaller number

Verified: keep the raw hand-written baseline (the C controls in `bench/perf/kernels/c`) and distinguish logical work elimination from faster execution of each source operation. Checked arithmetic is language behavior, so a control that omits overflow checks diagnoses cost without changing the baseline.

- Reject any candidate that wins on one case while regressing common-case, sparse/late-escape, small-input, or malformed-input controls (include full valid, invalid, empty, and non-ASCII controls).
- Never compare against a stale build or opaque benchmark wrapper that adds per-call overhead.

Apply when: optimizing a helper, a lowering path, or a runtime routine.
Evidence: [program results](../../../bench/perf/results.md#programs), [kernel baselines](../../../bench/perf/kernels/README.md), commit `48b25d38` historical rejected studies.
Verify: time and allocation counts before and after on one machine across all control shapes; behavior tests unchanged.
