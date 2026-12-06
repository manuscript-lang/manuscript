[Wiki](../index.md) › [Standard-library design](index.md)

# Pick the failure mode by cause, then the shape

Decision (Chinmay, 2026-11-16): absence is `T?` (`null`), invalid external data is `Result`, and a true programming bug (`[]` out of bounds, integer overflow, undeclared CLI flag) faults. Bad caller values (size, count, radix, budget) return `Error` (`EINVAL`) or `null` rather than crashing; counts at or below zero with a natural empty meaning (`take`, `drop`, `repeated`, `chunks`, `windows`, `cycle`, `split` caps) return empty.

- Canonical wording lives in [Choosing a failure](../../../documentation/core-language/errors/_index.md#choosing-a-failure-in-the-standard-library).
- `List.get` was removed (use `xs[i]` or `xs.get_or(i, fallback)`); `Deque`, `Queue`, and `PriorityQueue` provide `get(index)`.

Apply when: designing any fallible read, lookup, or conversion.
Evidence: [core.mn](../../../src/stdlib/core/core.mn), [collections rules](../../../documentation/core-language/types/collections.md).
Verify: out-of-range `[]` faults; `get_or` returns fallback; `mn search unwrap` finds nothing.
