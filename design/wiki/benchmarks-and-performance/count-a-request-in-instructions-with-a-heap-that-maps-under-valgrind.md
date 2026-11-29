[Wiki](../index.md) › [Benchmarks and performance](index.md)

# Count a request in instructions, with a heap that maps under valgrind

Verified: count a request in instructions rather than wall clock, which is too noisy on shared VMs to see a 5% change (instructions per request are stable to ~0.3%). Run `valgrind --tool=callgrind` with `MS_THREADS=1` so idle threads do not spin the reactor loop, and divide the total by the counted requests.

If the request profile is flat (no function above ~3%), the cost is layering (promise table, events, header tables, per-request strings) rather than one hot loop.

Apply when: profiling or optimizing a server or allocation-heavy path with callgrind.
Evidence: [http-tail notes](https://github.com/manuscript-lang/manuscript/blob/48b25d38/bench/perf/http-tail/README.md), [web results](../../../bench/perf/results.md#web).
Verify: callgrind total divided by request count is within 1% across two runs of the same binary.
