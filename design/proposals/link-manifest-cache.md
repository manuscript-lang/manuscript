# Program link manifest cache (`.mslink`) for sub-second `ms1` warm builds

* Status: Approved (2026-12-06; checked at `ac96fab1`; independent skeptical design review applied — all 4 `ms1` soundness gaps and pruning/verify edge cases fixed)
* Authors: Antigravity
* Implementation: `compiler/` (`ms1`, this PR)
* Direction: Put caching and build-speed energy into self-hosted `ms1` (`compiler/`) rather than C (`src/`), which is being retired (owner direction, 2026-12-06).

## Summary

- **Problem:** Even when every `.o` file is already cached in `.ms-cache/`, a warm `ms1 build` / `ms1 run` still runs `check`, `own`, `lower`, `opt`, `emit`, and CGU hashing across all modules (**12.3 s** Release / **3.9 s** Debug on 164k-line `tools/ms1/cli/ms.toml`).
- **Change:** Add a lock-free per-program link manifest `<cache>/<compiler_id>/link/<xx>/<prog_key>.mslink` in `compiler/cache` and `compiler/cli`, jumping straight from `load` to `lld` when all referenced `.o` files exist.
- **Decision:** Ship `.mslink` in `ms1` (`compiler/`) as Stage 4a, then follow with Stage 4b per-module early-cutoff `.o` bypass in `ms1` for sub-second 1-file body edits.

## Motivation

- **Measured on `tools/ms1/cli/ms.toml` (~164k lines, 291 user modules, 2-core Linux amd64, `ac96fab1`):**
  - After pass speedups (PRs #8337, #8340, #8341): `load` 215 ms (warm `.msmod`), `check` 1,127 ms, `own` 1,223 ms, `lower` 474 ms, `opt` 2,760 ms (Release) / 2 ms (Debug), `emit` 5,758 ms (Release) / ~50 ms (Debug), `object` 500 ms (100% `.o` hits), `link` 220 ms = **~12.3 s** Release / **~3.9 s** Debug despite zero source edits.
- **Sub-second workflows unlocked:** repeated `ms1 run` / `ms1 build`, switching back to previously built branches/commits, and CI builds restored from `MANUSCRIPT_CACHE_DIR` (~215 ms `load` + ~220 ms `lld` = **~0.45 s**).
- **Non-goals (Stage 4b follow-up):** skipping `check`/`own`/`lower`/`opt`/`emit` for unchanged modules on a *brand-new* 1-file body edit.

## Detailed design

One rule: **a `.mslink` hit is valid only when `ProjectGraph` loaded cleanly with zero diagnostics/cycles, every byte that can influence checking, lowering, optimization, or `.o` emission is hashed into `prog_key`, and every referenced `.o` file exists in `obj/`.**

### 1. Storage layout and format

Stored beside `obj/` and `mod/` inside the existing generation-scoped `.ms-cache/` (`tools/ms1/cache/src/cache.ms`):

```text
<cache_root>/<compiler_id_16>/
  obj/<xx>/<key32>.o
  mod/<xx>/<key32>.msmod
  link/<xx>/<prog_key32>.mslink
```

- **Format (~10 KiB for 300 CGUs):**
  - Line 1: `MSLK1 <uses_runtime:0|1> <count>` (`count > 0`)
  - Next `<count>` lines: `<key32>` (32 lowercase hex chars, ordered identically to `obj_paths` passed to `lld`, including `tables_set.o` when multi-CGU).
- **Validation & atomicity:** Written via sibling temp file + atomic rename; parser strips optional `\r` (Windows parity) and rejects `count == 0`, non-32-hex keys, line-count mismatch, or trailing garbage (degrading cleanly to a miss). `cache_prune` sweeps `link/` alongside `obj/` and `mod/` under `MS_CACHE_MAX_MB`.

### 2. Complete `prog_key` contract (32-hex truncated SHA-256)

Computed right after `load_input_cached_with_keys(..., prune: false, active_mod_keys)` (`tools/ms1/cli/src/check_file.ms:186`) — **never** for `/dev/stdin` — and only when `graph.problems.is_empty() and graph.diags.is_empty() and collect_graph_diags(graph).is_empty() and not graph.modules.is_empty()`:

- **Domain tag:** `"ms1-link-manifest-v1"`.
- **Compiler, backend & mode:** `compiler_id` (16-hex binary build ID), `backend_lib_id` (16-hex build ID of `libLLVM` for Release/MinSizeRel or `libcranelift` for Debug), `host_triple()`, `level` (`debug`/`release`/`minsizerel`), `tests`, `need_main`, `drops_enabled()` (`MS_DROPS`), `force_split` (`MS_CGU_SPLIT`). (`--static`, `-o`, and `--link` only affect `lld`, so they compose with `.mslink` without invalidating it.)
- **Stdlib identity:** `graph.stdlib_root` (`tools/ms1/hir/src/c_ops.ms:53`) and sorted `(key, value)` entries of `graph.stdlib_sources` (`tools/ms1/project/src/loader.ms:910-919` — covers `core/intrinsics.ms` and `collections/ordering.ms`, which live outside `graph.modules`).
- **Module graph (in `0..graph.modules.length()` index order, preserving `m.id`, entry `modules[0]`, and `dwarf_dir = dirname(modules[0].path)`):**
  - For each module `m`: `m.id`, exact `m.path` (embedded in `!DIFile` in Release at `emit_llvm.ms:5295` and DWARF/tables in Debug), `m.is_stdlib`, full `m.source` bytes (which includes virtual `[embed]` modules synthesized by `tools/ms1/project/src/embed.ms:146`), `m.deps`, and sorted `(spec, dep_id)` entries of `m.spec_to_dep`.
  - `graph.topo_order` (`attached_packages` is only read by `lint_project`, not `build`/`run`).

### 3. Lookup, link fast path, pruning, and `MS_CACHE=verify`

- **`CacheMode.On` (hit path):**
  1. `cache_link_lookup` (explicitly gated on `cache.mode == CacheMode.On`) reads and strictly parses `link/<xx>/<prog_key>.mslink`.
  2. For each `obj_key`, `cache_lookup` verifies `obj/<xx>/<obj_key>.o` exists, is non-empty, and touches its mtime. Any missing `.o` falls back cleanly to a full build.
  3. On full hit: skip `check`, `own`, `lower`, `opt`, `verify`, `emit`, and CGU hashing completely; pass the cached `.o` paths plus runtime/`--link` inputs straight to `link_object_files`, log `link cache: hit (<N> objs)` under `MS_BUILD_TIMES=1`, and do **not** run `cache_prune` (mtimes were already refreshed).
- **`CacheMode.On` (miss path):** Run `check` → `own` → `lower` → `opt` → `emit` → `object` → `link`. Only when the build succeeds with zero diagnostics and every `.o` is stored in `obj/` (no scratch-only objects), store `link/<xx>/<prog_key>.mslink` and run `cache_prune` pinning `prog_key + obj_keys + mod_keys`.
- **`CacheMode.Verify`:** Never skip; run the full build, serialize the fresh `.mslink` payload, run `cache_link_verify_bytes` even when `not cache.writable`, and fail on any byte mismatch.
- **`CacheMode.Off`:** Bypass `.mslink` read/write completely.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/cache/src/cache.ms` | Add `link_dir`, `cache_link_{lookup,store,verify_bytes}`, include `link/` in `cache_prune` | `tools/ms1/cache/src/cache_test.ms` (hit, miss, corrupt, verify, prune) |
| `tools/ms1/cli/src/check_file.ms` | Expose graph-only load + check-from-graph helpers using `prune: false` | `tools/ms1/cli/src/check_file_test.ms` |
| `tools/ms1/cli/src/{cache_keys,main}.ms` | Compute `prog_key`, wire `.mslink` hit/miss/verify/store into `build_file`, `cmd_build` (`--json` included), and `cmd_run` (bypassing `/dev/stdin`) | `ms1` build/run hit, edit invalidation, deleted-`.o` fallback, `MS_CACHE=verify`, `MS_BUILD_TIMES=1` benchmark |

## Alternatives considered

- **Do nothing:** Repeated `ms1 build` / `ms1 run` / CI runs still pay 3.9 s Debug / 12.3 s Release even with 100% `.o` hits.
- **Duplicate into C `src/` too:** Retired per owner direction (2026-12-06); keeping Stage 4 focused on `ms1` doubles delivery speed toward sub-second `ms1` builds.
- **Cache the linked executable directly:** Duplicates ~45 MiB executables per `-o` / `--link` / `--static` combination, whereas `.mslink` is ~10 KiB and composes cleanly with `lld`.

## Stages

1. **Stage 4a (this PR):** `.mslink` program link manifest in `ms1` (`compiler/`), gated by unit tests, `MS_CACHE=verify`, `repo-check`, and dated `bench/perf/compile-time/results.md` numbers.
2. **Stage 4b (follow-up PR):** Per-module early-cutoff `.o` bypass + parallel `emit_llvm_cgus` in `ms1` for sub-second 1-file body edits.
