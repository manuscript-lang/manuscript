# Compile time: Manuscript vs Go (2026-10-31)

Machine: 4 cores, Linux. ms built from current checkout (`make build`, release, LLVM tools present). Go 1.x from /usr/local/go.

## Workload (gen.py 40 25 10)
40 directories ("packages") x 25 files, 10 functions + a record/impl per file, cross-file and cross-package imports (acyclic, 3 per file). main reaches every function (an earlier run where only a chain was reachable built in 2s, so ms prunes unreachable code; Go does not). Both programs print the same result (13811947).
- Manuscript: 121,961 lines, 1,000 files. Go: 154,958 lines (braces).

## Results (wall, cold)
| Step | Time |
| --- | --- |
| go build (cold cache) | 10.2 s (21.5 s CPU) |
| go build, 1 file touched | 0.23 s |
| mn check (parse + check) | 1.8 s |
| mn build --emit mir (+ lower/MIR) | 2.9 s |
| mn build --build-type Debug (Cranelift) | 10.5 s |
| mn build, Cranelift release (MS_BACKEND=cranelift) | 12.3 s |
| mn build, Release (LLVM) | 293 s (user 279 s: one thread) |

Release LLVM stage, run by hand on the emitted IR (78 MB, 1.93M lines): `opt default<O3>` 146 s, `llc -O3` 91 s, `opt default<O1>` 104 s.

Binary sizes: Go 8.4 MB, ms debug 14.7 MB, ms cranelift 11.2 MB.

## Bottlenecks
1. Release = one monolithic LLVM module through one `opt` and one `llc` process, single-threaded: ~97% of the 293 s. 28x slower than Go cold; Cranelift release is on par with Go (12 s vs 10 s) but single-threaded (Go used 2.1x CPU).
2. No incremental build: `mn build` again recompiles everything (Go's touch-one-file rebuild is 0.23 s). `.ms-cache` caches nothing at object level.
3. Front end is cheap (check 1.8 s, lowering +1.1 s). Debug/Cranelift backend + link ~7.6 s, also single-threaded.

## Proposed fixes (unimplemented)
- Split the LLVM IR into N partitions (by module/SCC, N = cores) and run opt+llc in parallel; expected up to ~4x here. Needs cross-partition inlining care (hot-library helpers are already a separate bitcode).
- Per-function/per-module object cache keyed by content hash (also gives incremental builds), for Cranelift and LLVM.
- Parallelize Cranelift function compilation (functions are independent).
- Size-based fallback: above a threshold, release uses O1 or Cranelift (O1 only saves ~30%, so Cranelift fallback is the real escape hatch).
- Add `MS_TIMINGS=1` per-phase output; none exists today, so phases above are inferred from check/emit/build deltas and the manual opt/llc run.
Caveat: synthetic code; real programs with heavier generics/closures may shift front-end costs.

## Priority
Incremental builds first (per-module/function object cache keyed by content hash), then parallel LLVM partitioning and the rest.

Reproduce: `bench/perf/tools/compile_time.mn` (set `SKIP_LLVM=1` to skip the 5-minute release step).

## Contract-indexed `implements` (2026-11-02)

Workload `gen.py 40 25 10` (122k lines; `@std/io/io.mn` import path), `mn check`, release, base `c30abc7d`, callgrind instruction counts, one machine, diagnostics output byte-identical.

| Build | Ir | wall |
| --- | --- | --- |
| before | 14.45G | 1.9 to 2.6 s |
| `methods_by_contract` index | 8.65G (-40%) | 2.4 s (noisy VM) |

`Checker::implements` was 40% inclusive (32.2M calls, linear scan of all methods). Proposal: `design/proposals/checker-type-interning.md`.

## Parallel LLVM units (2026-11-03)

Base `a460b7ef`, 4-core Linux VM, `mn build --build-type Release`, cold `.ms-cache`, one run each (noisy VM). Workload `bench/perf/tools/compile_time.mn` with `40 25 10` (122k lines) and `6 25 10` (18.6k lines).

| Workload | before | after | 
| --- | --- | --- |
| 122k lines | 350 s | 60 s (user 157 s) |
| 18.6k lines | 16.9 s | 6.4 s |

Same program output. `opt -time-trace` on the 122k-line IR (142 s of `opt`) showed `ms_entry`, a 33k-line generated `main`, taking 60 s alone, so the serial part now bounds the large case. Programs under 2 MiB of function text per unit are unchanged. See [parallel LLVM modules](../../../design/wiki/compiler/large-programs-compile-as-parallel-llvm-modules.md).

## Pipelined Cranelift codegen (2026-11-03)

Base `1ef45ec5`, 4-core Linux VM, `mn build --build-type Debug`, cold cache, workload `40 25 10` (122k lines), `MS_TIMINGS` "codegen done" (includes 0.25 s of MIR optimize), four alternating runs each.

| Build | codegen done |
| --- | --- |
| before (256-function batches) | 3.52, 2.99, 3.12, 3.17 s (median 3.15) |
| after (pipeline) | 3.04, 3.19, 2.88, 2.66 s (median 2.96) |

Before the change the loop (2.36 s) was lower 0.49 s, Cranelift compile 1.41 s wall in batches (5.6 CPU-s), define 0.44 s; lowering and defining left the cores idle each batch. Now they overlap; the object is byte-identical to the batched build's. The loop is CPU-bound on 4 cores, so the gain is small here (about 6%) and grows with cores. Forcing the single-pass register allocator for all Debug builds would save another 0.57 s but grows the binary 40% (14.8 to 20.6 MB) and slows code, so it is not done.

## Rust added (2026-11-06)

Base `f3a09110` plus the Rust generator in `bench/perf/tools/compile_time.mn`, 4-core Linux VM, `ms` Release build (`make build`), cold builds, one run each (noisy VM). Command: `mn run bench/perf/tools/compile_time.mn` (122k lines of Manuscript, 156k lines of Go, 151k lines of Rust; `SKIP_RUST=1` skips the Rust steps). All three binaries print the same result (15467800). Go 1.24.7, rustc 1.97.0.

The Rust program is one crate with 40 modules of 25 files, the closest match for Go's 40 packages. Each Rust step starts with `target/` removed.

| step | time |
| --- | --- |
| go build (cold) | 10.52 s |
| mn check | 1.60 s |
| mn build --emit mir | 2.40 s |
| mn build Debug (Cranelift) | 4.82 s |
| mn build Cranelift release | 7.20 s |
| mn build Release (LLVM) | 43.81 s |
| cargo check | 16.80 s |
| cargo build (debug) | 17.96 s |
| cargo build --release | 30.48 s |

Manuscript check is 10.5 times faster than `cargo check`, and Manuscript Debug is 2.2 times faster than Go and 3.7 times faster than `cargo build`. Manuscript Release (LLVM) is 1.4 times slower than `cargo build --release`. A single crate gives Rust less parallelism than 40 crates would; a workspace of 40 crates was not measured.

`go vet ./...` (Go's type-check-only step, cold build cache) took 12.26 s and 10.94 s on two runs, 11.6 s on average; with a warm cache it took 2.01 s. Manuscript check is 7.2 times faster than the cold average.
