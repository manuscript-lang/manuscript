[Wiki](../index.md) › [Testing and conformance](index.md)

# Scaling gate compares growth ratios, not wall time

Verified: `make scaling-check` (`tools/scaling-check.ms`, run manually/on-demand) generates inputs at 1k, 10k, and 100k (plus `release_loopfree` at 800/1600/6400 and `test_owners`/`test_branches`) and fails when `(t100k - t1k) / (t10k - t1k)` exceeds 30 (linear is ~10, quadratic ~100), retrying noisy bounds twice and keeping the lowest ratio.

- Any pass walking a function, file, or list per instruction, token, or element must use an index-anchored side table or persistent set rather than rescanning or cloning `O(N)` per-block sets.
- Compare instruction counts (`valgrind --tool=callgrind`) before treating a 15–20x wall ratio as algorithmic.

Apply when: adding a compiler pass, formatter/LSP file scan, or stdlib container operation.
Evidence: [tools/scaling-check.ms](../../../tools/scaling-check.ms), [containers.ms](../../../tests/checks/scaling/containers.ms), [proposal](../../proposals/scaling-gate.md).
Verify: `make scaling-check`; add a shape to `generate` or `containers.ms` for new unbounded input.
