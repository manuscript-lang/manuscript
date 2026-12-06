# Incremental rebuild results

Script: `mn run bench/perf/tools/compile_time_incremental.mn` (generated project: 1,001 files, 122,957 lines, about 12,000 functions; each scenario edits one file, builds, restores it). 4 cores, Linux, one run per cell, so treat differences under 0.5 s as noise.

## 2026-12-06, Stage 3 (`.msmod` frontend cache + `ms1` build-speed fixes, PRs #8321, #8323, #8325, Stage 3b)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, `compiler/cli/mn.toml` (~164k lines, 286–287 user modules, 309–343 total modules/CGUs):

| Compiler & mode | Scenario | Wall / phase breakdown (`MS_BUILD_TIMES=1`) | Cache hits / misses & disk size |
| --- | --- | --- | --- |
| C `ms` `check` | `MS_CACHE=off` | 562.7 ms | uncached |
| C `ms` `check` | Warm `.msmod` (PR #8325) | 426.4 ms (`MS_CACHE=verify` 286/286 byte-identical) | `mod/` 5.7 MiB (compact ULEB128/delta) |
| `ms1` `check --only types` | `MS_CACHE=off` | `load` 320.2 ms, `check` 975.5 ms (down from 1,996 ms), `own` 2,367.1 ms | uncached |
| `ms1` `check --only types` | Warm `.msmod` | `load` 169.7 ms (1.9× faster), `check` 988.0 ms, `own` 2,428.6 ms | `mod cache: 343 hit, 0 miss`; `mod/` 7.8 MiB |
| `ms1` Debug (`ms1 -> ms2`) | Cold (after #8321 + #8323 + Stage 3b) | 15.8 s (`load` 421 ms, `check` 965 ms, `own` 2.37 s, `codegen` 1.02 s, `object` 10.83 s, `link` 0.25 s) | `mod 0/336`, `obj 0/309` |
| `ms1` Debug (`ms1 -> ms2`) | Warm (after Stage 3b) | 5.27 s (`load` 159 ms, `check` 989 ms, `own` 2.37 s, `codegen` 1.01 s, `object` 492 ms, `link` 0.22 s) | `mod 336/0`, `obj 309/0`; `MS_CACHE=verify` 100% byte-identical |

Compared to the Stage 2 `ms1` Debug baseline on the same VM (`77.8 s` cold / `11.8 s` warm), parallel Cranelift CGUs + `FlowContext` sharing + deferring `cx.mod_asts[mi].clone()` past fast paths + per-file `.msmod` AST caching + `CguKeyIndex` local type interning and per-file source hashing cut `ms1` Debug builds **4.9× cold** (77.8 s -> 15.8 s) and **2.2× warm** (11.8 s -> 5.27 s), with `load` dropping 2.0× (320 ms -> 159 ms), `check` dropping >2.0× (1,996 ms -> 965 ms), and warm `object` dropping 3.9× (1,909 ms -> 492 ms). On a 151-file project (`163` CGUs), warm `ms1` Debug builds complete in 157 ms (`load` 26.8 ms, `object` 13.8 ms).

## 2026-12-06, `74712911` (Stages 1–2: per-file CGUs and `.ms-cache/` `.o` cache in C `ms` and `ms1`)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, one run per cell.

Generated 1,001-file / 122,957-line project (`mn run bench/perf/tools/compile_time_incremental.mn`, C `ms`):

| Scenario | Debug | Release |
| --- | --- | --- |
| Cold | 9.12 s | 57.46 s |
| No change | 6.03 s | 7.51 s |
| Change a constant | 6.05 s | 7.60 s |
| Add a statement | 6.22 s | 7.97 s |
| Add a function | 6.28 s | 8.01 s |
| Edit a shared module | 6.09 s | 7.91 s |

Self-hosted compiler (`compiler/cli/mn.toml`, ~164k lines, 284 modules, 289–311 CGUs; Release C `ms` cache size on disk: 54 MiB):

| Compiler & mode | Scenario | Wall / phase breakdown (`MS_BUILD_TIMES=1`) | Cache hits / misses |
| --- | --- | --- | --- |
| C `ms` Release | Cold | 251.40 s (`codegen` 32.8 s, `object` 216.3 s, `link` 0.23 s) | 0 hit, 289 miss |
| C `ms` Release | Warm | 32.95 s (`codegen` 28.7 s, `object` 2.02 s, `link` 0.19 s) | 289 hit, 0 miss |
| C `ms` Release | 1-file edit (`clean_command.mn`) | 59.36 s (`codegen` 29.2 s, `object` 27.8 s, `link` 0.20 s) | 287 hit, 2 miss |
| `ms1` Debug | Cold | 77.8 s (`frontend` 8.81 s, `codegen` 0.89 s, `object` 67.9 s, `link` 0.18 s) | 0 hit, 311 miss |
| `ms1` Debug | Warm | 11.8 s (`frontend` 8.96 s, `codegen` 0.89 s, `object` 1.78 s, `link` 0.17 s) | 311 hit, 0 miss |
| `ms1` Release | Single-unit baseline (`#8305`) | 515.3 s (`frontend` 9.42 s, `codegen` 79.6 s, `object` 425.8 s, `link` 0.41 s) | 0 hit, 1 miss |
| `ms1` Release | Multi-CGU cold (`#8316`) | 244.4 s (`frontend` 8.98 s, `codegen` 75.5 s, `object` 159.7 s, `link` 0.18 s) | 0 hit, 310 miss |
| `ms1` Release | Multi-CGU warm (`#8316`) | 85.2 s (`frontend` 8.90 s, `codegen` 75.6 s, `object` 0.61 s, `link` 0.15 s) | 310 hit, 0 miss |

Release object compilation drops 7.2×–7.7× end-to-end on the 122k-line incremental benchmark (57.5 s to 7.5–8.0 s across all single-file edits), 2.67× cold and 264× warm on `ms1` Release `object`, and 38× warm on `ms1` Debug `object`. Warm rebuild time is now dominated by frontend checking/lowering in Debug (6.0 s in C `ms`, 8.96 s = 76% in `ms1`) and by LLVM IR text generation in `ms1` Release (75.6 s).

## 2026-11-30, 500k lines, cold builds

Script: `mn run bench/perf/tools/compile_time.mn -- 130 25 10` (`SKIP_RUST=1`), base `dbcf32ef84`, 4-core Linux VM, one run per cell. Generated project: 3,250 files, 498,187 lines of Manuscript (508,539 of Go); both print 13398128. Each package has a driver that `main` calls twice, so no single function absorbs the program.

| Step | Time |
| --- | --- |
| `go build`, cold cache | 28.4 s |
| `mn check` | 4.3 s |
| `mn build --emit mir` | 8.6 s |
| `mn build --build-type Debug` | 19.6 s (2.1 GB peak) |
| `mn build` (Release, LLVM) | 100.3 s (4.5 GB peak) |

The generator before this change called every file from one `main`; the optimizer folded all of it into one 410k-instruction function and the Debug build was killed at 14 GB (see the wiki's one-huge-function note). The old generator also wrote two Manuscript strings without the `f` prefix, so its checksum differed from Go's; both are fixed.

## 2026-11-16, `9f09fd55` (no incremental backend work; the whole-build mtime cache was still present)

| Scenario | Debug | Release |
| --- | --- | --- |
| Cold | 5.94 s | 41.07 s |
| No change (hit in the whole-build mtime cache, removed by #4200) | 0.02 s | 0.04 s |
| Change a constant | 6.13 s | 40.79 s |
| Add a statement | 6.19 s | 40.62 s |
| Add a function | 6.42 s | 41.83 s |
| Edit a shared module | 5.88 s | 39.76 s |

Every edit costs a cold build. Per phase (`MS_TIMINGS=1`, second run): Debug 2.3 s check and lower, 0.2 s MIR, 2.9 s Cranelift (6.5 s CPU), 0.1 s link; Release 2.4 s, 0.8 s, 33.8 s (about 100 s CPU), 0.1 s. Release IR diffs after one edit: a constant changed 1 of 4 units (2 lines); a statement plus a function changed all four.

## 2026-11-16, checker speedups (`claude/checker-speed`)

`mn check` on the same generated project, 4 cores, callgrind instructions (one run) and median of seven wall runs: 11.7 B and 2.05 s on `3d8676894`; 5.1 B and 1.55 s after. Causes: borrow arrays indexed by the program-wide binding uid, a scan over every method per structural-property question, `Info` clones in the effect scan, two copies of every declaration in inherent-impl desugaring, and `closeable` per binding.

## Caller size cap in the inliner (2026-11-30, reverted)

Reverted the same day: the cap is a threshold tuned on this one generated program and changed almost no real program's code; see the [wiki](../../../design/wiki/compiler/large-programs-compile-as-parallel-llvm-modules.md#one-huge-function-still-compiles-on-one-thread).

Base `0a28fa2a`, 4-core Linux VM, release `ms`, cold builds, workload `compile_time_project.mn` `40 25 10` (122k lines). Same program output (15523342).

| Step | before | after |
| --- | --- | --- |
| `mn build --build-type Debug` | 10.3, 11.7, 11.6 s | 4.0, 4.6, 4.8 s |
| `mn build` (Release, LLVM) | 34.0 s | 18.1 s |

Before, the optimized `main` held 57k MIR instructions (all 1,000 once-called callees inlined) and compiled alone on one Cranelift worker while the others idled. Cap sweep (Debug, one run each): 10k 3.7 s, 20k 4.0 s, 40k 4.3 s, 80k 5.6 s, 200k 10.6 s. Optimized MIR with and without the cap is byte-identical for 127 of 128 programs under `bench/`, `examples/` and `tools/` (the exception is the `copy_report` tool's `main`) and for 508 of 511 programs under `tests/` and `src/stdlib/`.

## Front end: three whole-symbol scans become lookups (2026-11-30)

Base `5dbc459b`, 4-core Linux VM, release `ms`, workload `40 25 10`. Callgrind instructions for `mn build --emit mir` (check plus lowering): 13.81 G before, 9.76 G after (-29%). Wall, five runs: `--emit mir` median 1.69 s to 1.55 s; `mn check` 1.29 s to 1.09 s. The emitted MIR is byte-identical.

| Cost before | Cause | Now |
| --- | --- | --- |
| `fn_symbol_at` 5.5% | lowering found a callee's symbol by scanning every symbol, per call | one flat table by (module, node), shared with the checker's `symbol_of` |
| `standard_interface` 6.7% | each native method lookup on a primitive scanned every symbol for a standard interface by name | the standard library's type symbols listed once, compared by interned name |
| `ms_check_signatures` 4.5% self | five loops over every symbol per module (quadratic in modules) | the module's own symbol range, recorded by the declare pass |

## Interface-argument specialization skips callers with nothing to specialize (2026-11-30)

Workload `40 25 10`, release `ms`, callgrind of `mn build --emit mir --opt`: 27.26 G before, 25.99 G after (-4.7%); `opt_inline_specialize_iface_args` 1.58 G to 0.34 G in a Debug build profile. It ran two value analyses (known vtables, value origins) on every function before checking whether the function calls any callee a copy could be made of; it now checks first. Optimized MIR is byte-identical on the workload and on 262 programs under `bench/`, `examples/`, `tools/` and `tests/lang/`. Debug wall time moves within noise (about 0.1 to 0.2 s of 4 s).
