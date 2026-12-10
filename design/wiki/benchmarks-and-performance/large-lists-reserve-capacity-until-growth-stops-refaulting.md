[Wiki](../index.md) › [Benchmarks and performance](index.md)

# A growing large list extends in place

Verified (2026-12-10): with mimalloc a list that doubled to tens of MiB copied itself into never-touched pages and faulted each page twice (#7169). The in-tree heap (`src/base/heap*.c`) gives every block above 64 KiB its own mapping with room reserved to grow: a resize inside the reservation only commits the tail, and past it Linux `mremap` moves the pages without copying. The 8M-element fill loop went from 57 ms, 32,331 page faults and 101 MB peak RSS to 28 ms, 15,887 faults and 65 MB.

- `List[T](reserve: n)` is a capacity hint again, not a workaround; the benchmarks do not need it.
- macOS and Windows have no `mremap`: past a reservation they copy, but each reservation is 4x the size at that moment, so a doubling list copies once per two doublings, not once per doubling.
- Library buffers (`read_all`) grow through the same path and need no hint.
