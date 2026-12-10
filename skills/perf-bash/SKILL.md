---
name: perf-bash
description: Find, measure and fix performance gaps in Manuscript (run speed, compile speed, memory) with before/after numbers, add benchmarks, or close gaps as not planned with evidence. Use for "perf bash" and perf issues.
---

# Perf bash

Chinmay's words: "make sure manuscript is as fast as C and Rust... not just small kernels but key tasks engineers typically do"; natural code should be fast without hand-tuning, and a fallback to C for speed means the compiler or stdlib is not fast enough yet. Fast means fast to run and fast to compile Manuscript programs.

1. **Start from data.** Read [benchmarks wiki](../../design/wiki/benchmarks-and-performance/index.md) and `bench/perf/README.md`. Pick a gap from `bench/perf/results.md` or an open perf issue and reproduce it on a Release build (`cmake --preset release && cmake --build --preset release`; `make build` is the `ci` preset and not a speed baseline). Realistic programs count more than single-primitive probes.
2. **Measure before changing.** Count instructions (`valgrind --tool=callgrind`) and page faults before reading wall time, and take medians of many runs; single cases in full runs vary about 40%. Compare against checked C (overflow and bounds checks on), Rust or Go. Be skeptical of a 2x win over Rust: it usually means an unfair baseline.
3. **Fix the general layer.** Better data structures and algorithms, general MIR passes (fusion, jump threading), and ordinary stdlib `.ms` beat a C special case. Never tune for one benchmark; out-of-the-box types, enums, generics and collections must be fast. Do not fall back to C to hide a gap. A new fast path is a shared MIR operation, not a one-off. Run a spike before a big rewrite.
4. **Measure compile cost too**, before and after, and keep compile time linear in source size.
5. **Prove it.** Same machine, same suite, before/after medians in the PR. Add a control benchmark for the neighboring case the fast path must not slow. A change that slows another suite is revised or closed. A fix not worth its code is closed not-planned with the numbers and what was tried; record rejected experiments in the wiki.
6. **Stay portable and safe.** A Linux fast path needs a macOS and Windows equivalent. A perf fix that adds a bug is reverted.
7. **Record.** Add a dated section to the suite results with revision and machine; never edit old numbers. Land with [create-pr](../create-pr/SKILL.md), citing the benchmark page and revision.

Spin up threads per area (stdlib hot paths, collections, MIR passes, I/O, startup, compile speed) and keep going until nothing new shows up.

## Adding a benchmark

Use an ordinary program (parser, interpreter, codec, server, data tool). Write the Manuscript version first with its driver in `bench/perf/tools/` ([drivers](../../design/wiki/benchmarks-and-performance/benchmark-drivers-are-ms-programs-in-one-flat-directory.md)). Port it to Rust, Go and C with the same algorithm, data layout, allocation pattern and concurrency, so a gap is the language and not the program. Every version prints the same checksum; the driver fails on a mismatch. Add the suite to the `bench/perf/README.md` table and run `make bench-check`.

Follow [standing project rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md).
