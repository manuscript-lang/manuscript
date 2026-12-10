[Wiki](../index.md) › [Benchmarks and performance](index.md)

# A single-shot allocation benchmark measures first touch

Verified (2026-11-23, then mimalloc): the same 8000-insert `Map[Int, Int]` block took 1.8 ms the first time a process ran it and 0.22 ms the second time, because the heap committed and faulted its first pages up front. The in-tree heap maps address space without committing it (Windows commits a whole 8 MiB segment, which is charge, not touched memory), so the first run pays only for pages it touches.

Read a short allocation-heavy benchmark against a second run before blaming the loop's code; instruction counts hide first-touch cost because both runs execute the same instructions.
