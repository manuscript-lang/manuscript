[Wiki](../index.md) › [Benchmarks and performance](index.md)

# `mn run` builds Debug: time `mn build` binaries

Verified: `mn run` defaults to a Debug build (light LLVM optimization), `mn build` to Release. A parse of 2.8 MB of HTML measured 2,000 ms through `mn run` and 150 ms built, so a probe timed under `mn run` shows a gap that is not there. Build the probe with `mn build` (or `mn run --build-type Release`) before calling anything slow.

Apply when: timing a probe or program to look for a perf gap.
