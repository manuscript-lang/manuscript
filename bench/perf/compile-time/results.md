# Incremental rebuild results

Script: `ms run bench/perf/tools/compile_time_incremental.ms` (generated project: 1,001 files, 122,957 lines, about 12,000 functions; each scenario edits one file, builds, restores it). 4 cores, Linux, one run per cell, so treat differences under 0.5 s as noise.

## 2026-12-06, Stage 4b-2c (header-only `.msmod` v3 loading & parallel AST hydration on `.mslink` misses)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, base `aebce48d`, self-hosted `ms1` (Release binary). Measured on 164k-line `tools/ms1/cli/ms.toml` (325 modules, 298 Debug CGUs; 5 alternating warm-`.mslink` runs) and 100-/300-file synthetic projects:

| Workload & mode | Scenario | `load` / `link-cache` (`MS_BUILD_TIMES=1`) | Notes |
| --- | --- | --- | --- |
| `tools/ms1/cli/ms.toml` (164k lines, 325 modules) Debug | Before (Stage 4b-2b, full AST decode on warm `.mslink`, 5-run median) | `load` `311.4 ms` (`264.3, 294.1, 311.4, 359.9, 365.5`), pre-link `376.7 ms` | 2 vCPUs |
| `tools/ms1/cli/ms.toml` Debug | After (Stage 4b-2c, header-only `.msmod` v3, 5-run median) | **`load` `201.1 ms`** (`197.5, 200.1, 201.1, 211.0, 227.4`), pre-link **`260.3 ms`** | **35.4% faster `load`** (-110.3 ms), **30.9% faster pre-link** (-116.4 ms) |
| `tools/ms1/cli/ms.toml` Debug | 1-file body edit (`clean_command.ms`) | `load` `197.2 ms` + `hydrate` **`50.9 ms`** = **`248.1 ms`** (`obj 296/2`, `object 871 ms`) | Even on `.mslink` miss, `load + hydrate` beats prior `load` by 63 ms |
| 100-file project Release / Debug | Warm `.mslink` | `load` **`14.6–22.5 ms`** (`link-cache 17.5–24.9 ms`, total ~0.13–0.17 s) | `hydrate 1.0 ms` on miss; `MS_CACHE=verify` passed Release & Debug |
| 300-file project Release / Debug | Warm `.mslink` | `load` **`50.7–58.5 ms`** (`link-cache 61.0–66.5 ms`) | `hydrate 6.2 ms` on miss; `MS_CACHE=verify` passed Release & Debug |

Prefixing `.msmod` v3 with a compact graph header (`has_diags`, verbatim `import_paths`, `intrinsic_specs`), checking magic+version before SHA-256, hoisting `native_intrinsic_modules()`, skipping AST decoding on warm `load_graph_for_build` hits, and hydrating deferred payloads in parallel via `decode_ast_verified` (zero second SHA-256) cuts warm `.mslink` `load` by **35.4%** on 164k lines and speeds up cold and 1-file edit loads as well. Verified with `ast_codec_test.ms` (5/5), `check_file_test.ms` (`deferred` 10-module parallel hydration + cycle detection), and `MS_CACHE=verify` on 100-/300-file Release and Debug builds.

## 2026-12-06, Stage 4b-2b (parallel `compiler/own`, lazy `parking_funcs`, and frozen closure facts)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, base `33f0b60d`, self-hosted `ms1` (Release binary). Measured on the 164k-line self-hosted compiler (`tools/ms1/cli/ms.toml`, 277 user / 334 total modules, 5 alternating warm-`.msmod` runs):

| Workload & mode | Scenario | `own` phase (`MS_BUILD_TIMES=1`, 5-run median) | Notes |
| --- | --- | --- | --- |
| `tools/ms1/cli/ms.toml` (164k lines, 334 modules) `ms1 check --only types` | Before (Stage 4b-2a, sequential `own`) | `1,415.0 ms` (`1394.7, 1395.6, 1415.0, 1419.5, 1474.0`) | 2 vCPUs |
| `tools/ms1/cli/ms.toml` `ms1 check --only types` | After (Stage 4b-2b, parallel `own` + lazy `parking_funcs` + frozen `cf`) | **`1,136.4 ms`** (`1107.5, 1108.4, 1136.4, 1201.5, 1224.1`) | **19.7% faster** on 2 vCPUs; scales up to 8 workers |

Precomputing closure capture facts (`cf.mutates`, `cf.calls_env`, `cf.changes`) to fixpoint before the function loop removes redundant per-function `captures_changed`/`capture_changes`/`captures_called` work in `check_moves` and makes `check_func_ownership` read-only on shared state, allowing deterministic strided parallel batching across `min(available_parallelism, 8)` workers (batch 0 in place on the calling thread, `workers - 1` `Promise` workers, exact `0..n_funcs` reassembly). Replacing `parking_funcs`'s full-HIR `holders` scan with lazy `root_at` lookups and a pre-filtered call-edge list eliminates ~85% of binary searches and full-HIR fixpoint scans. Verified with `own_parallel_test.ms` (64+ functions, 4 workers, move/borrow/generic-abstract/closure diagnostics + `FnOwnFacts` parity) and `MS_CACHE=verify` on 100-file Release & Debug builds.

## 2026-12-06, Stage 4b-2a (`compiler/opt` in-place parallel pass, O(N) deferred inlining, fast opcode bailouts, zero-alloc operand walks)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, base `b60647aa`, self-hosted `ms1` (Release binary). Measured on the 164k-line self-hosted compiler (`tools/ms1/cli/ms.toml`, 325 total modules, 283 Release / 298 Debug CGUs) and the 100-file Release/Debug synthetic project:

| Workload & mode | Scenario | Wall / phase breakdown (`MS_BUILD_TIMES=1`) | Cache hits / misses |
| --- | --- | --- | --- |
| `tools/ms1/cli/ms.toml` (164k lines, 325 modules) Release | Cold | 293.0 s (`load` 166 ms, `check` 936 ms, `own` 1,039 ms, `lower` 343 ms, **`opt` 2,010 ms**, `verify` 145 ms, **`codegen` 5,396 ms**, `object` 285.0 s, `link` 246 ms) | `mod 325/0`, `obj 0/283` |
| `tools/ms1/cli/ms.toml` Release | Warm `.mslink` | **0.48 s** (`load` 210 ms, `link-cache` 32 ms, `link` 236 ms) | `mod 325/0`, `link cache: hit (283 objs)` |
| `tools/ms1/cli/ms.toml` Release | 1-file body edit (`clean_command.ms`) | **16.3 s** (`load` 197 ms, `frontend` 2,146 ms, `lower` 341 ms, **`opt` 1,920 ms**, `codegen` 3,344 ms, `object` 10.64 s, `link` 240 ms) | `mod 324/1`, `obj 280/3` |
| `tools/ms1/cli/ms.toml` Debug | Cold | 14.7 s (`load` 437 ms, `check` 936 ms, `own` 1,027 ms, `lower` 350 ms, `opt` 50 ms, `codegen` 769 ms, `object` 11.18 s, `link` 298 ms) | `mod 0/325`, `obj 0/298` |
| `tools/ms1/cli/ms.toml` Debug | Warm `.mslink` | **0.50 s** (`load` 207 ms, `link-cache` 32 ms, `link` 261 ms) | `mod 325/0`, `link cache: hit (298 objs)` |
| `tools/ms1/cli/ms.toml` Debug | 1-file body edit (`clean_command.ms`) | **3.88 s** (`frontend` 2,240 ms, `codegen` 773 ms, `object` 564 ms, `link` 300 ms) | `mod 324/1`, `obj 296/2` |
| 100-file project Release | Cold | 1.14 s (`load` 25 ms, `frontend` 46 ms, `lower` 3.3 ms, **`opt` 10.1 ms**, `codegen` 44 ms, `object` 969 ms, `link` 80 ms) | `mod 0/100`, `obj 0/79`; `MS_CACHE=verify` passed |
| 100-file project Debug | Cold | 0.34 s (`load` 19 ms, `frontend` 38 ms, `codegen` 7.3 ms, `object` 219 ms, `link` 79 ms) | `mod 100/0`, `obj 0/109`; `MS_CACHE=verify` passed |

Compared to the Stage 4a `tools/ms1/cli/ms.toml` baseline on the same VM (`opt` 2,634 ms, `codegen` 6,328 ms) — even after upstream fixpoint range analysis landed in the meantime — `optimize_mir_in_place` (zero `MirModule` clones, batch 0 in place on the calling thread, early `prune_dead_funcs`), O(N) deferred inlining substitution with cached `live_insts`, fast opcode presence bailouts in `strjoin`/`strgrow`/`splitview`/`fuse`/`range`, single-pass `range` when `loop_caps` is empty, and zero-allocation `mark_inst_operands`/`count_inst_uses` cut `ms1` Release `opt` by **24–27%** (`2,634 ms -> 1,920–2,010 ms`, >11× faster than C `ms`'s `22.4 s` on the same compiler). Combined with Stage 4a/4b-1 caching, a 1-file body edit on the 164k-line compiler runs in **3.88 s Debug** and **16.3 s Release** (`280/283` `.o` hits, 18× faster than cold), and zero-edit warm `.mslink` builds complete in **0.48 s Release / 0.50 s Debug**.

## 2026-12-06, Stage 4b-1 (MIR-keyed Release CGU cache + parallel LLVM IR emission in `ms1`)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, base `bb4592c6`, self-hosted `ms1` (Release binary). Multi-file synthetic projects exercising interfaces (`MOP_IFACE_BOX`, `MOP_IFACE_IS`, `MOP_IFACE_CALL`) and `List.sort`:

| Workload & mode | Scenario | Wall / phase breakdown (`MS_BUILD_TIMES=1`) | Cache hits / misses |
| --- | --- | --- | --- |
| 100-file project Release | Cold | 1.21 s (`load` 26 ms, `frontend` 46 ms, `codegen` 47 ms, `object` 1,022 ms, `link` 93 ms) | `mod 0/100`, `obj 0/79` |
| 100-file project Release | Warm `.mslink` | **0.14 s** (`load` 19 ms, `link-cache` 23 ms, `link` 94 ms) | `mod 100/0`, `link cache: hit (79 objs)` |
| 100-file project Release | 1-file body edit (`m50.ms`) | **0.19 s** (`load` 16 ms, `frontend` 43 ms, `codegen` 30 ms, `object` 27 ms, `link` 90 ms) | `mod 99/1`, `obj 78/1`; `MS_CACHE=verify` passed |
| 100-file project Debug | 1-file body edit (`m50.ms`) | **0.15 s** (`load` 20 ms, `frontend` 42 ms, `codegen` 10 ms, `object` 13 ms, `link` 81 ms) | `mod 99/1`, `obj 108/1`; `MS_CACHE=verify` passed |
| 300-file project Release | Cold | 5.08 s (`load` 94 ms, `frontend` 165 ms, `codegen` 142 ms, `object` 4,674 ms, `link` 96 ms) | `mod 0/300`, `obj 0/306` |
| 300-file project Release | Warm `.mslink` | **0.18 s** (`load` 34 ms, `link-cache` 40 ms, `link` 101 ms) | `mod 300/0`, `link cache: hit (306 objs)` |
| 300-file project Release | 1-file body edit (`m150.ms`) | **0.32 s** (`load` 38 ms, `frontend` 108 ms, `codegen` 74 ms, `object` 32 ms, `link` 100 ms) | `mod 299/1`, `obj 305/1`; `MS_CACHE=verify` passed |

Probing `.ms-cache/obj/` with canonical MIR keys before emitting LLVM IR skips IR generation for every unchanged worker CGU and `__ms_common`, cutting 1-file Release body edits on a 300-file project to **0.32 s** (16.1× faster than cold, 305/306 `.o` hits, `MS_CACHE=verify` 100% byte-identical) while emitting cold misses in parallel across cores. Splitting `emit_inst` into five focused category helpers also dropped its stack-check frame estimate from 422 KiB to well under `MS_STACK_SLOT` (512 KiB) so worker `Promise` tasks run without stack overflow.

## 2026-12-06, Stage 4a (`ms1` pass speedups #8337/#8340/#8341 + `.mslink` program link manifest)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, base `8905ae82`, self-hosted `ms1` (Release binary). Warm `.mslink` numbers are medians of 5 runs:

| Workload & mode | Scenario | Wall / phase breakdown (`MS_BUILD_TIMES=1`) | Cache hits / misses |
| --- | --- | --- | --- |
| `tools/ms1/cli/ms.toml` (~164k lines, 291 user / 339 total modules) Release | Cold (after #8337 + #8340 + #8341) | 336.7 s (`load` 527 ms, `check` 1,014 ms, `own` 1,141 ms, `lower` 381 ms, `opt` 2,634 ms, `verify` 160 ms, `codegen` 6,328 ms, `object` 327.2 s, `link` 266 ms) | `mod 0/339`, `obj 0/297` |
| `tools/ms1/cli/ms.toml` Release | Warm `.mslink` (Stage 4a, median of 5: 475, 508, **524**, 528, 548 ms) | **0.52 s** (`load` 202 ms, `link-cache` 32 ms, `link` 266 ms) | `mod 339/0`, `link cache: hit (297 objs)` |
| 100-file project (`125` modules) Release | Cold | 1.67 s (`load` 113 ms, `frontend` 253 ms, `codegen` 127 ms, `object` 1,118 ms, `link` 123 ms) | `mod 0/125`, `obj 0/61` |
| 100-file project Release | Warm `.mslink` (median of 5: 139, 147, **147**, 150, 165 ms) | **0.15 s** (`load` 28 ms, `link-cache` 4 ms, `link` 100 ms) | `mod 125/0`, `link cache: hit (61 objs)` |
| 100-file project Debug | Cold | 0.64 s (`load` 32 ms, `frontend` 140 ms, `codegen` 32 ms, `object` 349 ms, `link` 89 ms) | `mod 125/0`, `obj 0/113` |
| 100-file project Debug | Warm `.mslink` (median of 5: 127, 130, **130**, 134, 134 ms) | **0.13 s** (`load` 26 ms, `link-cache` 5 ms, `link` 88 ms) | `mod 125/0`, `link cache: hit (113 objs)` |

Compared to the Stage 2 warm `ms1` Release build on `tools/ms1/cli/ms.toml` (85.2 s) and post-pass-speedup warm Release (12.3 s), `.mslink` cuts zero-edit / branch-switch / CI-cache-hit `ms1` Release builds to **0.52 s** (**23.5×** faster than post-pass-speedup warm, **163×** faster than Stage 2 warm). `MS_CACHE=verify` (both writable and read-only cache directories), 1-file edit invalidation, branch-switch restore hits, cleared-`mod/` hits, deleted-`.o` fallback, and corrupt-`.mslink` recovery all pass.

## 2026-12-06, Stage 3 (`.msmod` frontend cache + `ms1` build-speed fixes, PRs #8321, #8323, #8325, Stage 3b)

2-core Intel Xeon 2.30 GHz Linux amd64 VM, `tools/ms1/cli/ms.toml` (~164k lines, 286–287 user modules, 309–343 total modules/CGUs):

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

Generated 1,001-file / 122,957-line project (`ms run bench/perf/tools/compile_time_incremental.ms`, C `ms`):

| Scenario | Debug | Release |
| --- | --- | --- |
| Cold | 9.12 s | 57.46 s |
| No change | 6.03 s | 7.51 s |
| Change a constant | 6.05 s | 7.60 s |
| Add a statement | 6.22 s | 7.97 s |
| Add a function | 6.28 s | 8.01 s |
| Edit a shared module | 6.09 s | 7.91 s |

Self-hosted compiler (`tools/ms1/cli/ms.toml`, ~164k lines, 284 modules, 289–311 CGUs; Release C `ms` cache size on disk: 54 MiB):

| Compiler & mode | Scenario | Wall / phase breakdown (`MS_BUILD_TIMES=1`) | Cache hits / misses |
| --- | --- | --- | --- |
| C `ms` Release | Cold | 251.40 s (`codegen` 32.8 s, `object` 216.3 s, `link` 0.23 s) | 0 hit, 289 miss |
| C `ms` Release | Warm | 32.95 s (`codegen` 28.7 s, `object` 2.02 s, `link` 0.19 s) | 289 hit, 0 miss |
| C `ms` Release | 1-file edit (`clean_command.ms`) | 59.36 s (`codegen` 29.2 s, `object` 27.8 s, `link` 0.20 s) | 287 hit, 2 miss |
| `ms1` Debug | Cold | 77.8 s (`frontend` 8.81 s, `codegen` 0.89 s, `object` 67.9 s, `link` 0.18 s) | 0 hit, 311 miss |
| `ms1` Debug | Warm | 11.8 s (`frontend` 8.96 s, `codegen` 0.89 s, `object` 1.78 s, `link` 0.17 s) | 311 hit, 0 miss |
| `ms1` Release | Single-unit baseline (`#8305`) | 515.3 s (`frontend` 9.42 s, `codegen` 79.6 s, `object` 425.8 s, `link` 0.41 s) | 0 hit, 1 miss |
| `ms1` Release | Multi-CGU cold (`#8316`) | 244.4 s (`frontend` 8.98 s, `codegen` 75.5 s, `object` 159.7 s, `link` 0.18 s) | 0 hit, 310 miss |
| `ms1` Release | Multi-CGU warm (`#8316`) | 85.2 s (`frontend` 8.90 s, `codegen` 75.6 s, `object` 0.61 s, `link` 0.15 s) | 310 hit, 0 miss |

Release object compilation drops 7.2×–7.7× end-to-end on the 122k-line incremental benchmark (57.5 s to 7.5–8.0 s across all single-file edits), 2.67× cold and 264× warm on `ms1` Release `object`, and 38× warm on `ms1` Debug `object`. Warm rebuild time is now dominated by frontend checking/lowering in Debug (6.0 s in C `ms`, 8.96 s = 76% in `ms1`) and by LLVM IR text generation in `ms1` Release (75.6 s).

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
