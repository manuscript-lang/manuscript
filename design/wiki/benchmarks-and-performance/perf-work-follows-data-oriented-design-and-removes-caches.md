[Wiki](../index.md) › [Benchmarks and performance](index.md)

# Perf work follows data-oriented design and tries a faster design before a cache

Decision (Chinmay, 2026-11-02): ask four questions of every perf change and slow design.
1. How would this be rewritten data-oriented?
2. Can a hash table become a flat array, pointers become indices, the most-used data be packed into the index's upper bits?
3. Explore a faster design before adding or keeping a cache; keep a cache only when measurement shows no redesign matches it, and record that measurement.
4. Should this array of structures be a structure of arrays?

Reason: a cache hides a slow lookup behind invalidation rules and memory; an index-addressed layout makes the lookup cheap and removes the rules. A cache removal must not slow neighboring controls. Worked case (2026-11-03): removing the runtime's large-block free list left JSON parse unchanged but cut `/io` from ~1830 to ~1530 req/s (page faults on 1 MiB blocks), so it stayed; the memory pile-up was fixed by [admission control](../runtime/large-write-payloads-take-a-pool-permit-before-the-copy.md).

Evidence: [perf-bash](../../../skills/perf-bash/SKILL.md), data-oriented compiler passes. Measurement rules: [measuring-speed.md](measuring-speed.md).
