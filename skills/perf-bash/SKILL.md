---
name: perf-bash
description: Find, measure, and fix performance gaps in Manuscript with before/after evidence, or close them as not planned with numbers. Use for "perf bash" and perf-issue requests.
---

# Perf bash

Read [benchmarks and performance](../../design/wiki/benchmarks-and-performance/index.md) and `bench/perf/README.md` first. Benchmarks are a profiling guide, not a gate.

1. **Pick the gap.** Start from `bench/perf/results.md` (and groups in `bench/perf/groups.txt`) or an open perf issue. Reproduce it with the matching suite's run script on a Release build (`cmake --preset release && cmake --build --preset release`, then `MS=.artifacts/build/release/src/cli/ms`; `make build` produces the `ci` preset, which is not a speed baseline).
2. **Measure before changing.** Compare instruction counts and page faults before tuning ([wiki](../../design/wiki/benchmarks-and-performance/index.md)). Rerun a flagged case alone with many samples; single cases in full runs vary about 40%.
3. **Fix in the right layer.** Prefer a general language or stdlib change in `.ms` over a C special case in the runtime. Add a control benchmark for the neighboring case the fast path must not slow (invalid input, small sizes, unions).
4. **Show before/after.** Same machine, same suite, medians. A change that slows another suite is revised or closed.
5. **Record.** Add a dated section to the suite's results rather than editing old numbers. A fix not worth its code is closed not-planned on the issue with the numbers and what was tried.
6. **Land** with [create-pr](../create-pr/SKILL.md); cite the benchmark page and revision.

A fix must help programs in general, with no special case for one benchmark.
Do not fall back to C to make a program fast: make Manuscript fast enough, with a general compiler or stdlib change, and take general wins before one-off ones. Everyday data structures (types, enums, generics, collections) must be fast in the general case. Be skeptical of a result that looks too good (a Manuscript win of 2x or more over Rust usually means an unfair baseline). Deleting or replacing code must not regress perf; fast paths are shared MIR operations the emitter inlines. Run an experiment or spike before a big rewrite. Release builds keep cross-file optimization and the vectorizer.

## Working practices

- **Count instructions before blaming an algorithm.** A large wall-time ratio can be cache and memory effects. See `make scaling-check`.
- **Measure compile cost as well as run time**, before and after.
- **Record rejected experiments** in the wiki with the result and the decision.
- **Existing primitives first.** A micro-optimization that needs a new primitive is not worth it; try what exists (for example `set` and `swap` on a list) first. Moving data should be almost free with a single heap: when it is not, find out why.
- **Portable and safe.** A Linux fast path needs equivalents on macOS and Windows. A perf fix that adds a bug is reverted.

## Adding a benchmark

Use an ordinary program (parser, interpreter, codec, server, data tool), not a single-primitive stress test. Write the Manuscript version first, with its driver in `bench/perf/tools/` ([drivers](../../design/wiki/benchmarks-and-performance/benchmark-drivers-are-ms-programs-in-one-flat-directory.md)). Port it to Rust, Go and C with the same algorithm, data layout, allocation pattern and concurrency, so a gap is the language and not the program. Every version prints the same checksum and the driver fails on a mismatch (Python may supply answers, never timings). Add a dated results section with revision and machine, add the suite to the `bench/perf/README.md` table, and run `make bench-check`.

Follow [standing project rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md) and [AGENTS.md](../../AGENTS.md#shared-guidance-and-checks).
