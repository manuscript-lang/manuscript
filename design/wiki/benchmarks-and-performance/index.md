[Wiki](../index.md) › Benchmarks and performance

# Benchmarks and performance

Perf methodology, profiling, and benchmark suite rules. Historical perf investigation folders live at commit `48b25d38`.

- [There is one perf suite, indexed by `groups.txt`](there-is-one-perf-suite-indexed-by-groups-txt.md): `make perf-list`, `make perf GROUP=<name>`, and a check that no benchmark sits outside the index.
- [Benchmark drivers are `mn run` programs in the flat `bench/perf/tools/` directory](benchmark-drivers-are-ms-programs-in-one-flat-directory.md): shared `lib.mn`, tested by `make bench-check`.
- [Performance and agent benchmarks are separate](performance-and-agent-benchmarks-are-separate.md): `bench/perf/` measures compiler/runtime speed; `bench/agent/` measures agent coding outcomes.
- [Benchmarks are a profiling guide, not a gate](benchmarks-are-a-profiling-guide-not-a-gate.md): results are comparable only on the same machine and revision.
- [The general suite covers many kinds of program, against Rust, Go and Node](the-general-suite-covers-programs-not-one-engineering-set.md): `bench/perf/suite/` is the general whole-program suite.
- [Perf work follows data-oriented design and tries a faster design before a cache](perf-work-follows-data-oriented-design-and-removes-caches.md): flat arrays and indices before hash tables and caches.
- [Platform parity means functional parity](platform-parity-means-functional-parity.md): each platform uses its best native fast path; no mirrored mechanism required.
- [`mn run` builds Debug: time `mn build` binaries](ms-run-builds-debug-so-time-ms-build.md): never measure `mn run` for speed baselines.
- [A win needs a baseline comparison, not just a smaller number](a-win-needs-a-baseline-comparison-not-just-a-smaller-number.md): compare against checked C controls and retain sparse/invalid/small-input controls.
- [Compare instruction counts first; a low-IPC gap points at libc](compare-instruction-counts-first-a-low-ipc-gap-points-at-lib.md): use `valgrind --tool=callgrind` instead of noisy single-run wall clock.
- [Count page faults before tuning a native that builds big buffers](count-page-faults-before-tuning-a-native-that-builds-big-buf.md): distinguish fault costs from compute.
- [Count a request in instructions, with a heap that maps under valgrind](count-a-request-in-instructions-with-a-heap-that-maps-under-valgrind.md): run `MS_THREADS=1` under callgrind and divide by request count.
- [Fewer allocations need wall time, not just counts](fewer-allocations-need-wall-time-not-just-counts.md): verify wall time on paired runs, not just allocation counts.
- [Consume library checksums and separate allocation phase from local cost](consume-library-checksums-and-separate-allocation-phase-from.md): keep checksums observable so the optimizer does not drop benchmark work.
- [Source-size gap versus TypeScript is lines and I/O ceremony, not syntax noise](source-size-gap-versus-typescript-is-lines-and-i-o-ceremony.md): measure token counts with `bench/agent/tokens.mn`.
- [Eager arena commit made a program's first large allocations slow](eager-arena-commit-made-the-first-large-allocations-slow.md): mimalloc arena behavior on first large allocations.
- [Large lists reserve capacity until growth stops refaulting](large-lists-reserve-capacity-until-growth-stops-refaulting.md): `List[T](reserve: n)` workaround for large growing lists (#7169).
- [Process start is two thread hand-offs, not library loading](process-start-is-two-thread-hand-offs-not-library-loading.md): measured start-up costs and the rejected experiments.
- [A read-modify-write is one API, not a syntactic pattern](a-read-modify-write-is-one-api-not-a-syntactic-pattern.md): `Map.update` lowers through `opt_probe` rather than pattern matching.
