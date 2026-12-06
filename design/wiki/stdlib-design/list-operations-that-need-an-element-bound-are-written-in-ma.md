[Wiki](../index.md) › [Standard-library design](index.md)

# List operations that need an element bound are written in Manuscript

Decision: `sum`, `min`, `max` and the comparator-less `sorted()`/`sort()` live in [collections.mn](../../../src/stdlib/collections/collections.mn), a bundled source module every program loads. Each group is a bounded or specialized receiver method (`fn List[T Comparable].binary_search`, `fn List[Int].sum`) in the same module that declares the type, so its methods apply without an import.

Apply when: adding a List operation that depends on an element contract, or changing `sortgen`'s recognized comparator shapes.
Evidence: [collections.mn](../../../src/stdlib/collections/collections.mn), [list-aggregates fixture](../../../tests/lang/stdlib/list-aggregates.mn), `list.sorted` and `list.sorted_natural` in `bench/perf/stdlib/lists_bench.mn`.
Verify: `make stdlib-bench BENCHFILTER=list.sort` shows `sorted_natural` within noise of `sorted`.
