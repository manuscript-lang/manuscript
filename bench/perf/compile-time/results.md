# Incremental rebuild results

Script: `ms run bench/perf/tools/compile_time_incremental.ms` (generated project: 1,001 files, 122,957 lines, about 12,000 functions; each scenario edits one file, builds, restores it). 4 cores, Linux, one run per cell, so treat differences under 0.5 s as noise.

## 2026-11-30, 500k lines, cold builds

Script: `ms run bench/perf/tools/compile_time.ms -- 130 25 10` (`SKIP_RUST=1`), base `dbcf32ef84`, 4-core Linux VM, one run per cell. Generated project: 3,250 files, 498,187 lines of Manuscript (508,539 of Go); both print 13398128. Each package has a driver that `main` calls twice, so no single function absorbs the program.

| Step | Time |
| --- | --- |
| `go build`, cold cache | 28.4 s |
| `ms check` | 4.3 s |
| `ms build --emit mir` | 8.6 s |
| `ms build --build-type Debug` | 19.6 s (2.1 GB peak) |
| `ms build` (Release, LLVM) | 100.3 s (4.5 GB peak) |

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

`ms check` on the same generated project, 4 cores, callgrind instructions (one run) and median of seven wall runs: 11.7 B and 2.05 s on `3d8676894`; 5.1 B and 1.55 s after. Causes: borrow arrays indexed by the program-wide binding uid, a scan over every method per structural-property question, `Info` clones in the effect scan, two copies of every declaration in inherent-impl desugaring, and `closeable` per binding.

## Caller size cap in the inliner (2026-11-30, reverted)

Reverted the same day: the cap is a threshold tuned on this one generated program and changed almost no real program's code; see the [wiki](../../../design/wiki/compiler/large-programs-compile-as-parallel-llvm-modules.md#one-huge-function-still-compiles-on-one-thread).

Base `0a28fa2a`, 4-core Linux VM, release `ms`, cold builds, workload `compile_time_project.ms` `40 25 10` (122k lines). Same program output (15523342).

| Step | before | after |
| --- | --- | --- |
| `ms build --build-type Debug` | 10.3, 11.7, 11.6 s | 4.0, 4.6, 4.8 s |
| `ms build` (Release, LLVM) | 34.0 s | 18.1 s |

Before, the optimized `main` held 57k MIR instructions (all 1,000 once-called callees inlined) and compiled alone on one Cranelift worker while the others idled. Cap sweep (Debug, one run each): 10k 3.7 s, 20k 4.0 s, 40k 4.3 s, 80k 5.6 s, 200k 10.6 s. Optimized MIR with and without the cap is byte-identical for 127 of 128 programs under `bench/`, `examples/` and `tools/` (the exception is the `copy_report` tool's `main`) and for 508 of 511 programs under `tests/` and `src/stdlib/`.

## Front end: three whole-symbol scans become lookups (2026-11-30)

Base `5dbc459b`, 4-core Linux VM, release `ms`, workload `40 25 10`. Callgrind instructions for `ms build --emit mir` (check plus lowering): 13.81 G before, 9.76 G after (-29%). Wall, five runs: `--emit mir` median 1.69 s to 1.55 s; `ms check` 1.29 s to 1.09 s. The emitted MIR is byte-identical.

| Cost before | Cause | Now |
| --- | --- | --- |
| `fn_symbol_at` 5.5% | lowering found a callee's symbol by scanning every symbol, per call | one flat table by (module, node), shared with the checker's `symbol_of` |
| `standard_interface` 6.7% | each native method lookup on a primitive scanned every symbol for a standard interface by name | the standard library's type symbols listed once, compared by interned name |
| `ms_check_signatures` 4.5% self | five loops over every symbol per module (quadratic in modules) | the module's own symbol range, recorded by the declare pass |

## Interface-argument specialization skips callers with nothing to specialize (2026-11-30)

Workload `40 25 10`, release `ms`, callgrind of `ms build --emit mir --opt`: 27.26 G before, 25.99 G after (-4.7%); `opt_inline_specialize_iface_args` 1.58 G to 0.34 G in a Debug build profile. It ran two value analyses (known vtables, value origins) on every function before checking whether the function calls any callee a copy could be made of; it now checks first. Optimized MIR is byte-identical on the workload and on 262 programs under `bench/`, `examples/`, `tools/` and `tests/lang/`. Debug wall time moves within noise (about 0.1 to 0.2 s of 4 s).
