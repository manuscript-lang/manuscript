[Wiki](../index.md) › [Benchmarks and performance](index.md)

# Large lists reserve capacity until growth stops refaulting

Verified: mimalloc has no remap, so a list that doubles to tens of MiB copies itself into never-touched pages and faults each page twice. The `hashing`, `dispatch`, and `lz` benchmarks reserve lists up front with `List[T](reserve: n)` as a tracked workaround (#7169).

- A growth factor of 4 (tried) takes the fill loop 79 to 66 ms and wastes up to 3x capacity; a transparent-huge-page hint on the new block (tried, not shipped) takes it to 43 ms on Linux only.
- Library buffers (`read_all`) grow the same way and are not fixed by a reserve in the benchmark source: `dedupe`, `jsonsum` and `report` carry that cost.
- The Rust, Go and JS ports of these benchmarks were not changed, so the gap to Rust for them excludes the growth cost.
