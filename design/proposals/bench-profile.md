# Per-function deterministic profiling for `ms bench --profile`

* Status: **Implemented** (2026-12-29, checked at `f8b119da`)
* Authors: Manuscript contributors
* Direction: Owner direction (2026-12-29): extend `ms bench` with `--profile` (per-function `mir_ops`, `allocs`, `bytes`, `clones` in text + JSON).

## Summary

- Problem: `ms bench --ops` reports whole-bench totals only, so finding which function drives MIR work, heap allocations, or `.clone()` calls requires Linux-only `valgrind --tool=callgrind`.
- Change: Add `--profile` to `ms bench` to attribute deterministic per-function `calls`, `mir_ops`, `allocations`, `allocated_bytes`, and `clones` per operation in both terminal tables and `--json` (`stats.profile`).
- Decision requested: Approved by owner (2026-12-29).

## Motivation

`VISION.md` states that profiling should show where time and work go deterministically across platforms so agents can optimize programs without guessing. Today `ms bench` reports total `allocations`, `allocated_bytes`, and (`--ops`) `mir_ops` per bench, which detects a regression (`--baseline`) but does not identify which function caused it.

## Proposed solution

```sh
ms bench bench.ms --profile
ms bench bench.ms --profile --json
```

In text mode, `ms bench --profile` prints an aligned table sorted by `mir_ops` descending right beneath each `BENCH` line. In `--json` mode, each bench's `stats` object includes a `profile` array of `{name, calls, mir_ops, allocations, allocated_bytes, clones}` objects normalized per operation.

## Detailed design

- **CLI (`src/cli/`):** Add `--profile` flag to `ms bench` (`FOR_BENCH`). Like `--ops`, `--profile` defaults `--iterations` and `--samples` to `1` when unset so instrumentation runs quickly and deterministically. `ms bench --profile` passes `MS_BENCH_PROFILE=1` to the bench subprocess and formats `stats.profile` when present.
- **Driver & cache (`src/driver/`):** Carry `bool profile` through `MsLinkRequest`, `MsLinkCacheRequest`, and `BackendOptions`, and include `job->profile` in `compute_link_key` so profiled and unprofiled builds never collide in `.ms-cache/`.
- **MIR instrumentation (`src/compiler/mir/mir_pipeline.c`):**
  - Assign dense 1-based IDs to every non-glue, non-`c_abi` function with blocks before `mir_expand`.
  - Before `mir_expand`, insert `msrt_prof_ops(fn_id, block_inst_count + 1)` at the start of every block (which also feeds global `ops_count`, preserving `stats.mir_ops`).
  - During `mir_lower_ops_ex`, emit `msrt_prof_clone()` immediately before every non-trivial lowered `MOP_Clone` in non-glue functions (excluding `LK_PLAIN` scalars and static string literals).
  - After `mir_depth_lower` and `mir_lower_ops_ex`, insert `prev = msrt_prof_enter(fn_id, display_name)` at block 0 and `msrt_prof_leave(prev)` before every `MT_RET` and `MT_FAULT` terminator. Because instrumentation lives purely in MIR, both LLVM (Release) and Cranelift (Debug) get identical behavior with zero backend duplication.
- **Runtime & allocator (`src/base/alloc.{h,c}`, `src/runtime/core/profile.c`, `src/runtime/core/scheduler.h`):**
  - `base/alloc.h` exposes `ms_alloc_set_profile_hook(MsAllocProfileHook)` backed by an atomic pointer. When `NULL` (all non-profiled runs), `hooked` stays false and the `ms_alloc` fast path pays zero overhead.
  - `MsTask.prof_fn` (with a `_Thread_local` fallback outside tasks) holds the active function ID so cooperative task switches preserve exact attribution.
  - `src/runtime/core/profile.c` stores counters in 32 exponential lock-free slabs (`256 << k` slots, up to 2^40 functions, no fixed cap, no reallocation moves, freed via `ms_release_at_exit`). Profiler slab allocations use `ms_heap_alloc_zeroed`/`ms_heap_alloc` directly so profiler bookkeeping never perturbs `RuntimeCounts` or recurses into the allocation hook.
- **Stdlib driver (`src/stdlib/test/bench.ms`, `src/stdlib/internal/abi/process.ms`):**
  - Wrap the counted run inside `measure()` with `msstd_core_profile_begin()` / `msstd_core_profile_end()` (ensuring `end` runs even on error) and append `"profile": [...]` from `msstd_core_profile_json(operations)` when `MS_BENCH_PROFILE=1`.

## Fit with the language

- **Memory model:** no change. Profiler memory is owned by the runtime and released at exit.
- **Agent ergonomics:** deterministic text table and structured `--json` (`stats.profile`) work identically on Linux, macOS, and Windows with no external profiler.
- **Names and syntax:** no language syntax change; one new `--profile` flag on `ms bench`.
- **Platforms:** identical on Linux, macOS, and Windows; uses only C11 atomics and `base/` primitives.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/base/alloc.{h,c}` | Optional `MsAllocProfileHook` | `base_alloc`, `core_alloc` |
| `src/runtime/core/{profile.c,alloc.h,scheduler.h}` | Lock-free slab profiler & JSON formatter | `core_alloc` |
| `src/compiler/mir/mir_pipeline.{h,c}` | MIR `--profile` instrumentation | `ms bench --profile` E2E (Debug + Release) |
| `src/driver/pipeline.{h,c}`, `backend.c` | Pass `profile` & hash in link cache key | `ms bench --profile` E2E |
| `src/stdlib/{internal/abi/process.ms,test/bench.ms}` | Profile window around counted run | `ms bench --profile` E2E |
| `src/cli/{invocation,test_command,test_run,bench_command,help_command}` | `--profile` flag, text table, help text | `tests/commands/help/bench`, `tools/e2e/cli.ms` |
| `src/compiler/verify/`, `lean/Manuscript/Runtime.lean` | Register `msrt_prof_*` as proven externs | `verify_unit` |

## Compatibility

Additive CLI flag (`--profile`) on `ms bench`. Unprofiled runs and `--ops` runs produce identical output and zero runtime overhead. `tests/commands/help/bench/expected/stdout` updates to document `--profile`.

## Alternatives considered

- **Do nothing:** agents have to guess which function dominates work or invoke Linux-only `callgrind`.
- **Separate `ms profile` subcommand:** duplicates bench discovery, filtering, fixtures, `--json`, and build options; rejected in favor of `ms bench --profile`.
- **Sampling CPU profiler:** non-deterministic across machines and CI runners, platform-specific (`perf_event_open`, mach threads, ETW), and cannot count exact `.clone()` or MIR op counts.
