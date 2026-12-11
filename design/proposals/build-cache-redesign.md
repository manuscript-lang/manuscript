# Build cache redesign: compact, fast, and sound

* Status: **Implemented** (2026-12-07, checked against `71b13cba`; skeptical review: Revise — all soundness, thread-safety, `.oz` I/O, split-`MsCache`, and line-budget findings addressed)
* Authors: Antigravity
* Implementation: this PR
* Supersedes: `optimized-mir-cache.md` (whole-module MIR blob storage)
* Direction: fast, low-disk, real-world build cache with near-instant incremental builds, zero slowdown to compiled programs, and fewer PRs (owner, 2026-12-07)

## Summary

- Problem: the build cache bloats disk (+32.2 MB per edit from whole-module MIR blobs), slows cold builds (+0.4 s) and real edits (+1.0 s), wastes 1.7 s on CGU hashing on 0 misses, evicts active `.o` files during mid-build pruning, misses `MS_OPT_OFF` in `.mslink`, and skips `.mslink` in `ms test`/`ms bench`.
- Change: remove the 32 MB whole-module MIR dump and redundant LZ4 layer, add per-module topological-wave ownership caching (`own_cache.c`) with early cutoff, unify deferred `O(1)` pruning across `check`, `own`, and `pipeline`, add sound output stamps for unchanged `ms build`, wire length-prefixed `mslink-v2` into `ms test`/`ms bench`, and eliminate quadratic/single-threaded bottlenecks in `load`, `mir_symbols`, `mir_cgu`, and `cache_keys`.
- Decision requested: none (private cache under `.ms-cache/`; zero language, ABI, or compiled-program behavior changes).

## Motivation

Measured on `tools/ms1/cli/ms.toml` (278 modules, ~160k lines, `ci` preset, 2-core Linux VM, commit `71b13cba`):

- **Disk bloat & negative ROI (`optimize_cached`)**: cold Debug cache is **157 MB** (`obj/` 120 MB, `mod/` 37 MB = 5 MB `.msmod` + one **32.2 MB** uncompressed whole-module MIR blob from `src/driver/backend.c:36`). Every real edit misses `optimize_cached`, slows `opt` by +1.0 s (double-encodes 32 MB), and writes another 32.2 MB into `mod/` (99 MB after 3 edits), blowing past `MS_CACHE_MAX_MB` and evicting `.o` files. Cold builds are +1.4 s slower in `opt` (`9.16 s -> 10.56 s`).
- **Unchanged rebuild latency**: unchanged `ms build` on `ms1` takes **698 ms** (`load` 356 ms + `link-cache` 54 ms + `lld` 277 ms); on `tools/repo-check.ms` **92 ms** (83 ms in `lld`); unchanged `ms test` on `tools/ms1/syntax` takes **549 ms** because `ms test` and `ms bench` never probe `.mslink`.
- **Emit/key overhead on 0 misses**: `emit` takes **1,683 ms** on `ms1` with 304/304 cache hits due to single-threaded unmemoized `mir_print_ty` in `mir_name_symbols`, single-threaded `mir_data_name_symbols`, `O(ncgus * program_size)` zeroing in `mir_cgu_plan_build`, and `O(ncgus * ntypes)` allocation/init + single-threaded hashing in `ms_cli_*_cgu_key`.
- **Soundness gaps**: `ms_cli_link_manifest_key` omits `MS_OPT_OFF` (`mir_optimize_config`), risking stale `.mslink` hits; `cache_keys.c:699` hashes `data->syms` in raw array order (spurious 4.77 MB `__ms_common` misses); `ms_mod_cache_end` (`mod_cache.c:635`) prunes mid-build with only `.msmod` keys, evicting active `.o` files, and uses an `O(N * K)` keep-key scan.
- **Non-goals**: no change to language semantics, optimizer passes, or generated machine code; no `.o` compression (zero-copy direct `lld` linking from OS page cache avoids 120 MB scratch write/unlink churn on Linux/macOS/Windows); no duplicate linked executables in `.ms-cache/`.

## Detailed design

1. **Remove whole-module `optimize_cached()` (`src/driver/backend.c`)**: call `mir_optimize` directly (drops `ms1` `mod/` after 3 edits from 99 MB to ~5 MB without needing a custom compression layer). Keep `mir_codec.c` intact for future per-function MIR caching once cross-function analyses are explicit inputs. `.o` files stay uncompressed so `lld` links zero-copy from page cache.
2. **Per-module incremental ownership cache & canonical `close.parts` display name (`src/compiler/own/own_cache.c`, `src/compiler/lower/lower_parts.c`, `src/compiler/mirpass/mir_pipeline.c`)**:
   - Run `ms_own_check_cached` in topological dependency waves over the combined import + cross-module call graph (running any cross-module `impl` call cycle together in one wave). Key each module's cached ownership facts `(uses, last, taken, result_borrows, escape_kept, escape_held, closers)` by `SHA-256("ms-own-v1", mod_key[m], sorted transitive deps' own_summary)` where `own_summary` hashes `(taken, result_borrows, escape_kept, escape_held, callee_may_hold_error)`. Early cutoff keeps downstream modules cached on body edits that preserve ownership summaries; any diagnostic falls back to a full uncached `ms_own_check` for identical error reporting.
   - Keep unique `close.parts.<MsTy>` internal names in `lower_parts.c` (preserving nominal cycle identity) while setting `b.func.display = "close.parts"` so `Debug -> Release -> MS_CACHE=verify` agrees and 1-line body edits hit the 4.44 MB `__ms_common` CGU. Add fixed-point `mark_ret_views()` in `mir_pipeline.c` to propagate `ret_view` onto `@borrows` wrappers.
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
   - `src/compiler/mirdata/mir_symbols.c`: memoize `mir_print_ty` per `MirTy` once; pre-collect internal function indices and run canonical hashing in `ms_parallel_for` (keeping `MsNames used` / `mir_name` sequential); parallelize `mir_data_name_symbols` rounds with per-worker `any_data_reloc` flags (keeping final naming sequential); canonically sort `data->syms` by `sym->name` and remap `MirData` symbol indices so emitters (`emit_data.c`, `cl_data.c`) and `cache_keys.c` all observe identical sorted order (preserving `MS_CACHE=verify` byte equality).
   - `src/compiler/mirdata/mir_cgu.c`: use per-worker `MsArena` (merged via `ms_arena_absorb` after `ms_parallel_for`) and per-worker generation-stamped sparse mark arrays + touched lists (`O(CGU_size)` instead of `O(ncgus * program_size)`).
   - `src/driver/cache_keys.c` + `src/driver/backend.c`: pre-resolve `backend_id` on the main thread before `ms_parallel_for`; use per-worker generation-stamped `CanonHash` scratch arrays (`O(CGU_size)` instead of `O(ncgus * ntypes)`); run CGU key computation and read-only `ms_cache_lookup` in parallel across cores.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/base/cache.{h,c}`, `cache_unit.c` | output stamp I/O, `O(1)` prune, stale `.tmp` cleanup | `base_cache` (`ctest`) |
| `src/compiler/project/load.c` | `O(1)` loaded map + import-resolve cache | `ctest`, `conform` |
| `src/compiler/check/mod_cache.c`, `src/compiler/check/facts.{h,c}`, `src/tooling/checked_input.{h,c}` | expose `mod_key`, `escape_kept`/`escape_held`, defer prune; wire `ms_own_check_cached` | `cache_run` |
| `src/compiler/own/own_cache.c`, `own.h`, `*.c` | per-module topological-wave ownership cache with early cutoff on `(taken, result_borrows, escape_kept, escape_held)` | `cache_run`, `MS_CACHE=verify`, `conform` |
| `src/compiler/lower/lower_parts.c` | canonical `"close.parts"` display name (preserving unique `close.parts.<MsTy>` identity) | `cache_run`, `MS_CACHE=verify`, `conform` |
| `src/compiler/mirpass/mir_pipeline.c` | `mark_ret_views()` propagating `ret_view` onto `@borrows` wrappers | `conform` |
| `src/compiler/mirdata/mir_symbols.c`, `mir_cgu.c` | memoized `mir_print_ty`, sorted `data->syms`, per-worker arenas & sparse marks, `ms_parallel_for` | `ctest`, `MS_CACHE=verify` |
| `src/cli/link_manifest.{h,c}`, `cache_keys.{h,c}`, `backend.c`, `pipeline.c`, `build_command.c`, `run_command.c`, `test_command.c`, `bench_command.c` | remove `optimize_cached`, `MS_OPT_OFF` in key, `mslink-v2`, output stamp, parallel CGU keys, unified prune | `cache_run`, `MS_CACHE=verify`, `make verify`, `make conform` |

## Alternatives considered

- **Do nothing**: keeps +32.2 MB/edit disk bloat, 1.7 s wasted CGU hashing, 698 ms unchanged `ms build`, 549 ms unchanged `ms test`, 1,093 ms whole-program `own` on every edit, `MS_OPT_OFF` stale-cache bug, and mid-build `.o` eviction.
- **Compress `.o` files to `.oz` or `.msmod` with LZ4**: `.oz` forces every incremental edit, `ms run`, `ms test`, and `ms bench` to create, write, and unlink 304 `.o` files (120 MB) to real disk; LZ4 on `.msmod` added ~450 lines for only 0.7 MB savings on `ms1` once the 32 MB MIR dump was deleted.
- **Skip MIR optimization passes in Debug**: regresses Debug allocation counts enforced by `count-check` (e.g. `field_string_append.ms`, `xml_stringify.ms`). Keeping the full optimizer preserves Debug allocation contracts.
- **Cache linked executables in `.ms-cache/`**: avoids `lld` on `ms run`/`ms test`, but duplicates ~25 MB executables per edit. Output stamps give 0 ms `lld` on unchanged `ms build` at ~100 bytes disk cost.

## Measured results

Measured on the same 2-core Linux VM (`ci` preset, `MS_BUILD_TIMES=1`):

| Workload | Before (`71b13cba`) | After | Speedup / Savings |
| --- | --- | --- | --- |
| `ms1` Warm unchanged `ms check` (285 modules) | 1,775 ms (`own` 1,093 ms) | **773 ms** (`own` **60 ms**, 285/285 hit) | **2.3× faster (`own` 18.3× faster)** |
| `ms1` 1-line leaf edit `ms check` (`main.ms`) | 1,813 ms (`own` 1,106 ms) | **789 ms** (`own` **86 ms**, 284/285 hit) | **2.3× faster (`own` 12.8× faster)** |
| `ms1` 1-line interior edit `ms check` (`lexer.ms`) | ~1,813 ms (`own` ~1,106 ms) | **833 ms** (`own` **87 ms**, 284/285 hit, early cutoff) | **2.2× faster (`own` 12.7× faster)** |
| `ms1` Warm unchanged `ms build` (same `-o`) | 698 ms | 99 ms (`load` 67 ms + `link-cache` 32 ms) | **7.0× faster** |
| `ms1` Warm unchanged `ms build` (`-o` deleted) | 698 ms | 337 ms (`load` 67 ms + `lld` 237 ms) | **2.1× faster** |
| `ms1` Disk (`mod/` + `own/` across 285 modules) | 99 MB (after 3 edits) | **8.2 MB** | **12× smaller** |
| `tools/ms1/syntax` warm unchanged `ms test` | 549 ms | 94 ms | **5.8× faster** |
| `tools/repo-check.ms` warm unchanged Debug `ms build` | 92 ms | 1.8 ms | **51× faster** |
| `tools/repo-check.ms` warm unchanged Release `ms build` | 90 ms | 1.7 ms | **53× faster** |

