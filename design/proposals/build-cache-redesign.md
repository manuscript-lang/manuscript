# Build cache redesign: compact, fast, and sound

* Status: **Implemented** (2026-12-07, checked against `71b13cba`; skeptical review: Revise — all soundness, thread-safety, `.oz` I/O, split-`MsCache`, and line-budget findings addressed)
* Authors: Antigravity
* Implementation: this PR
* Supersedes: `optimized-mir-cache.md` (whole-module MIR blob storage)
* Direction: fast, low-disk, real-world build cache with near-instant incremental builds, zero slowdown to compiled programs, and fewer PRs (owner, 2026-12-07)

## Summary

- Problem: the build cache bloats disk (+32.2 MB per edit from whole-module MIR blobs), slows cold builds (+0.4 s) and real edits (+1.0 s), wastes 1.7 s on CGU hashing on 0 misses, evicts active `.o` files during mid-build pruning, misses `MS_OPT_OFF` in `.mslink`, and skips `.mslink` in `ms test`/`ms bench`.
- Change: remove the 32 MB whole-module MIR dump, LZ4-compress `.msmod` entries, unify deferred `O(1)` pruning across `check` and `pipeline`, add sound output stamps for unchanged `ms build`, wire length-prefixed `mslink-v2` into `ms test`/`ms bench`, and eliminate quadratic/single-threaded bottlenecks in `load`, `mir_symbols`, `mir_cgu`, and `cache_keys`.
- Decision requested: none (private cache under `.ms-cache/`; zero language, ABI, or compiled-program behavior changes).

## Motivation

Measured on `tools/ms1/cli/ms.toml` (278 modules, ~160k lines, `ci` preset, 2-core Linux VM, commit `71b13cba`):

- **Disk bloat & negative ROI (`optimize_cached`)**: cold Debug cache is **157 MB** (`obj/` 120 MB, `mod/` 37 MB = 5 MB `.msmod` + one **32.2 MB** uncompressed whole-module MIR blob from `src/cli/backend.c:36`). Every real edit misses `optimize_cached`, slows `opt` by +1.0 s (double-encodes 32 MB), and writes another 32.2 MB into `mod/` (99 MB after 3 edits), blowing past `MS_CACHE_MAX_MB` and evicting `.o` files. Cold builds are +1.4 s slower in `opt` (`9.16 s -> 10.56 s`).
- **Unchanged rebuild latency**: unchanged `ms build` on `ms1` takes **698 ms** (`load` 356 ms + `link-cache` 54 ms + `lld` 277 ms); on `tools/repo-check.ms` **92 ms** (83 ms in `lld`); unchanged `ms test` on `tools/ms1/syntax` takes **549 ms** because `ms test` and `ms bench` never probe `.mslink`.
- **Emit/key overhead on 0 misses**: `emit` takes **1,683 ms** on `ms1` with 304/304 cache hits due to single-threaded unmemoized `mir_print_ty` in `mir_name_symbols`, single-threaded `mir_data_name_symbols`, `O(ncgus * program_size)` zeroing in `mir_cgu_plan_build`, and `O(ncgus * ntypes)` allocation/init + single-threaded hashing in `ms_cli_*_cgu_key`.
- **Soundness gaps**: `ms_cli_link_manifest_key` omits `MS_OPT_OFF` (`mir_optimize_config`), risking stale `.mslink` hits; `cache_keys.c:699` hashes `data->syms` in raw array order (spurious 4.77 MB `__ms_common` misses); `ms_mod_cache_end` (`mod_cache.c:635`) prunes mid-build with only `.msmod` keys, evicting active `.o` files, and uses an `O(N * K)` keep-key scan.
- **Non-goals**: no change to language semantics, optimizer passes, or generated machine code; no `.o` compression (zero-copy direct `lld` linking from OS page cache avoids 120 MB scratch write/unlink churn on Linux/macOS/Windows); no duplicate linked executables in `.ms-cache/`.

## Detailed design

1. **In-house LZ4 block compression (`src/base/lz4.{h,c}`)**: self-contained pure C (~315 lines), zero external dependencies. Frame: 4-byte magic (`"MSZ1"`), 4-byte LE uncompressed length, 1-byte flags (bit 0 = compressed; raw passthrough if compressed >= raw). Strictly bounds-checked decoder; corrupt/truncated inputs fail cleanly without over-allocation. Used transparently for `.msmod` in `base/cache.c` (already read into RAM; shrinks `ms1` `mod/` from 5 MB to ~2 MB with zero extra file I/O). `.o` files stay uncompressed so `lld` links zero-copy from page cache.
2. **Remove whole-module `optimize_cached()` (`src/cli/backend.c`)**: call `mir_optimize` directly. Keep `mir_codec.c` intact for future per-function MIR caching once cross-function analyses are explicit inputs.
3. **Unified, deferred, `O(1)` pruning (`src/base/cache.{h,c}`, `mod_cache.c`, `checked_input.c`, `pipeline.c`)**:
   - Remove `ms_cache_prune` from `ms_mod_cache_end`. Return/append the active `.msmod` keys and `any_stored` flag onto `MsCheckedInput`.
   - Linking commands (`build`, `run`, `test`, `bench`) pass `checked.mod_keep_keys` into `MsLinkRequest` so `ms_pipeline_link` runs `ms_cache_prune` **once** after linking with `mod + obj + link` keys all pinned together (and only when `any_stored` is true). Non-linking commands (`ms check`, `ms check-all`) prune once after `check` only when `mod_any_stored` is true.
   - Replace `O(N * K)` linear `key_is_kept` with an `O(1)` open-addressed hash table, and remove stale `.tmp.*` files older than 1 hour during prune.
4. **Sound `.mslink` v2 & output stamp (`src/cli/link_manifest.{h,c}`, `pipeline.c`, `test_command.c`, `bench_command.c`)**:
   - Hash `mir_optimize_config` (`MS_OPT_OFF`) into `ms_cli_link_manifest_key`.
   - Extend `.mslink` (`mslink-v2`) with length-prefixed test/bench names (`<nobjects>\n<key>\n...<ntests>\n<len> <name>\n...`) so names with special characters or newlines round-trip cleanly.
   - `ms test` and `ms bench` parse `MsTestOptions` first (so `--ops` sets `count_ops`), load with `imports_only = true` when `MS_CACHE=on`, probe `.mslink` to recover object keys and test/bench names, plan tests, and link directly on hit.
   - For non-temporary `ms build -o out` (`MS_CACHE=on`): compute `output_key` = SHA-256(`link_key`, resolved `lld` binary ID via `PATH` when bare, `static_libc`, `strip`, `quick`, `MS_FILES` directory entry sizes/mtimes, runtime archive paths/sizes/mtimes, `graph->link_files` and `request->link` paths/sizes/mtimes, plus macOS `dsymutil` presence / `.dSYM` bundle check on Darwin). Store atomic ~100-byte stamp `(output_key, out_size, out_mtime_ns)` under `<gen_dir>/link/<xx>/<out_hash>.stamp`. Check the stamp *before* `stat`-ing 304 `.o` files; on hit (and `stat(out)` matching `size` + `mtime_ns`, and `.dSYM` intact if recorded), skip `lld` completely (disable stamp if any input cannot be `stat()`'d).
5. **Eliminate quadratic/single-threaded bottlenecks with thread-safe parallel workers**:
   - `src/compiler/project/load.c`: replace `O(N)` `find_span` on `loader->loaded` with an `O(1)` open-addressed `LoadedMap` and cache `(importer_dir, import_path) -> canonical` in `Loader` to eliminate redundant `realpath()` syscalls.
   - `src/compiler/mir/mir_symbols.c`: memoize `mir_print_ty` per `MirTy` once; pre-collect internal function indices and run canonical hashing in `ms_parallel_for` (keeping `MsNames used` / `mir_name` sequential); parallelize `mir_data_name_symbols` rounds with per-worker `any_data_reloc` flags (keeping final naming sequential); canonically sort `data->syms` by `sym->name` and remap `MirData` symbol indices so emitters (`emit_data.c`, `cl_data.c`) and `cache_keys.c` all observe identical sorted order (preserving `MS_CACHE=verify` byte equality).
   - `src/compiler/mir/mir_cgu.c`: use per-worker `MsArena` (merged via `ms_arena_absorb` after `ms_parallel_for`) and per-worker generation-stamped sparse mark arrays + touched lists (`O(CGU_size)` instead of `O(ncgus * program_size)`).
   - `src/cli/cache_keys.c` + `src/cli/backend.c`: pre-resolve `backend_id` on the main thread before `ms_parallel_for`; use per-worker generation-stamped `CanonHash` scratch arrays (`O(CGU_size)` instead of `O(ncgus * ntypes)`); run CGU key computation and read-only `ms_cache_lookup` in parallel across cores.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/base/lz4.{h,c}`, `lz4_unit.c` | LZ4 block codec + roundtrip/corrupt tests | `base_lz4` (`ctest`) |
| `src/base/cache.{h,c}`, `cache_unit.c` | LZ4 `.msmod`, output stamp I/O, `O(1)` prune, stale `.tmp` cleanup | `base_cache` (`ctest`) |
| `src/compiler/project/load.c` | `O(1)` loaded map + import-resolve cache | `ctest`, `conform` |
| `src/compiler/check/mod_cache.c`, `src/tooling/checked_input.{h,c}` | defer prune; carry `mod_keep_keys` + `mod_any_stored` on `MsCheckedInput` | `cache_run` |
| `src/compiler/mir/mir_symbols.c`, `mir_cgu.c` | memoized `mir_print_ty`, sorted `data->syms`, per-worker arenas & sparse marks, `ms_parallel_for` | `ctest`, `MS_CACHE=verify` |
| `src/cli/link_manifest.{h,c}`, `cache_keys.{h,c}`, `backend.c`, `pipeline.c`, `build_command.c`, `run_command.c`, `test_command.c`, `bench_command.c` | remove `optimize_cached`, `MS_OPT_OFF` in key, `mslink-v2`, output stamp, parallel CGU keys, unified prune | `cache_run`, `MS_CACHE=verify`, `make verify`, `make conform` |

## Alternatives considered

- **Do nothing**: keeps +32.2 MB/edit disk bloat, 1.7 s wasted CGU hashing, 698 ms unchanged `ms build`, 549 ms unchanged `ms test`, `MS_OPT_OFF` stale-cache bug, and mid-build `.o` eviction.
- **Compress `.o` files to `.oz`**: shrinks `ms1` `obj/` ~3.5x on disk, but forces every incremental edit, `ms run`, `ms test`, and `ms bench` to create, write, and unlink 304 `.o` files (120 MB) to real disk, regressing incremental link latency (especially on Windows NTFS). Keeping `.o` zero-copy while deleting the 32 MB/edit MIR dump and compressing `.msmod` cuts disk bloat cleanly with zero link-time regression.
- **Cache linked executables in `.ms-cache/`**: avoids `lld` on `ms run`/`ms test`, but duplicates ~25 MB executables per edit. Output stamps give 0 ms `lld` on unchanged `ms build` at ~100 bytes disk cost.
- **Use `zlib` instead of in-house LZ4**: `ms_base` does not link `zlib` and `zlib` decompresses ~10x slower than LZ4.

## Measured results

Measured on the same 2-core Linux VM (`ci` preset, `MS_BUILD_TIMES=1`):

| Workload | Before (`71b13cba`) | After | Speedup / Savings |
| --- | --- | --- | --- |
| `ms1` Cold Debug (`MS_CACHE=on`) | 29,587 ms (157 MB) | 24,191 ms (124 MB) | -5.4 s (-18%), -33 MB |
| `ms1` Warm unchanged `ms build` (same `-o`) | 698 ms | 99 ms (`load` 67 ms + `link-cache` 32 ms) | **7.0× faster** |
| `ms1` Warm unchanged `ms build` (`-o` deleted) | 698 ms | 337 ms (`load` 67 ms + `lld` 237 ms) | **2.1× faster** |
| `ms1` 1-line body edit in `main()` | 16,792 ms | 12,606 ms (`load` 72 ms, `opt` 7.3 s, `emit` 1.9 s) | **-4.2 s (-25%)** |
| `ms1` Disk after cold + 3 edits | 228 MB (`mod/` 99 MB) | 141 MB (`mod/` 4.3 MB) | **-87 MB (-38%; `mod/` 23× smaller)** |
| `tools/ms1/syntax` warm unchanged `ms test` | 549 ms | 94 ms | **5.8× faster** |
| `tools/repo-check.ms` warm unchanged Debug `ms build` | 92 ms | 1.8 ms | **51× faster** |
| `tools/repo-check.ms` warm unchanged Release `ms build` | 90 ms | 1.7 ms | **53× faster** |

