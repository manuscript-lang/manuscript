# Header-only `.msmod` v3 loading for fast `.mslink` hits in `ms1`

* Status: Approved (2026-12-06; base `33f0b60d`; independent skeptical design review applied — all 6 soundness/dependency/double-hash findings incorporated)
* Authors: Antigravity
* Implementation: `compiler/syntax`, `compiler/project`, `compiler/cli` (`ms1`, this PR)

## Summary

- **Problem:** Even on a zero-edit warm `.mslink` build of 164k-line `tools/ms1/cli/ms.toml` (325–334 modules), `ms1` spends **200–330 ms** in `load` decoding ~500,000 AST nodes from `.msmod` files and scanning all 500,000 nodes for intrinsic member calls (`native_intrinsic_modules()`), only to discard every AST immediately when `try_link_from_manifest` hits `.mslink` and links in `236 ms`.
- **Change:** Bump `.msmod` (`tools/ms1/syntax/src/ast_codec.ms`) from version 2 to version 3 by placing a tiny graph header (`has_diags`, `import_paths`, `intrinsic_specs`) right after the 8-byte magic/version prefix, verify magic+version before SHA-256, add `decode_ast_header`, `decode_ast_verified`, and `decode_ast_with_header` (zero redundant SHA-256 passes), and defer full AST decoding in `load_graph_for_build` (when `CacheMode.On`) until `.mslink` misses or a graph/manifest error needs AST spans. Also hoist `native_intrinsic_modules()` outside the per-module loop in `loader.ms` and skip the `NK_MEMBER` scan when `intrinsic_specs` came from a cached `.msmod` header.
- **Decision:** Keep `.mslink` 100% content-addressed (still reading every source file and computing the exact same `link_manifest_key`) while cutting warm `.mslink` `load` by ~5–8× (~210 ms → ~30 ms) so 164k-line zero-edit builds drop from ~480 ms to ~300 ms, and eliminating redundant `NK_MEMBER` scans on warm loads for `ms check` and 1-file edits too.

## Motivation

- **Measured on `tools/ms1/cli/ms.toml` (~164k lines, 325–334 modules, 2-core Linux amd64):**
  - Warm `.mslink` Release build: `load` **210 ms** (44% of total wall time), `link-cache` 32 ms, `link` 236 ms → **478 ms** total.
  - Warm `.mslink` Debug build: `load` **207 ms**, `link-cache` 32 ms, `link` 261 ms → **500 ms** total.
- **What `link_manifest_key` (`tools/ms1/cli/src/cache_keys.ms:1562-1617`) reads from `ProjectGraph`:**
  - `graph.stdlib_root`, `graph.stdlib_sources`, `graph.topo_order`, and per-module `id`, `path`, `is_stdlib`, `source`, `deps`, `spec_to_dep`. It **never** reads `m.ast`.
- **Why `load_project_opts` (`tools/ms1/project/src/loader.ms:720-866`) currently decodes every AST:**
  1. `pf.ast.diags` (to detect parse diagnostics).
  2. `pf.ast.import_paths()` (verbatim, non-deduplicated import paths for the next wave and `m.deps`).
  3. Scanning `1..pf.ast.tags.length()` for `NK_MEMBER` matching `native_intrinsic_modules()` (currently allocating `native_intrinsic_modules()` inside the per-module loop on the main thread).
  4. `find_import_span_for_dep` / `collect_graph_diags` **only when an error exists** (bad package lock hash, parse diag, unresolved import, or import cycle).

## Detailed design

### 1. `.msmod` v3 header (`tools/ms1/syntax/src/ast_codec.ms`)

Bump `AST_CODEC_VERSION` from `2` to `3`. Keep `compiler/syntax` decoupled from `compiler/natives`:

- `export type AstHeader { has_diags Bool; import_paths List[String]; intrinsic_specs List[String]; body_offset Int }`
- `export type DecodedAst { header AstHeader; ast Ast }`
- `export fn encode_ast(ast Ast, intrinsic_specs List[String] = []) Bytes`:
  - Immediately after `"MSMA"` + `version(u32 LE = 3)`, write:
    1. `has_diags`: 1 byte (`0` if `ast.diags.is_empty()` else `1`).
    2. `import_paths`: `put_vu32(len)` + `put_str` for each `ast.import_paths()` verbatim in exact order (preserving duplicates so `m.deps` and `link_manifest_key` stay identical).
    3. `intrinsic_specs`: `put_vu32(len)` + `put_str` for each caller-supplied intrinsic stdlib spec (deduplicated in first-encounter order).
  - Followed by the exact existing SoA AST columns, diagnostics, span maps, and trailing 8-byte SHA-256 checksum over `0..len - 8`.
- **Verify magic + version before SHA-256:** check length (`>= 12 + AST_TRAILER_LEN`), magic `"MSMA"`, and `version == 3` before computing `sha256` so stale v2 files are rejected immediately without hashing. Reject `has_diags > 1` and guard string-list lengths with `rem_allows(data, r, n, 1)`.
- **`decode_ast_header(raw Bytes) AstHeader?`:** validates magic/version + trailing 8-byte SHA-256, parses header fields, records `body_offset`, and returns without touching the AST body.
- **`decode_ast_verified(raw Bytes, file_id UInt32, header AstHeader) Ast?`:** decodes the AST body starting at `header.body_offset` without re-hashing SHA-256, verifies `(not ast.diags.is_empty()) == header.has_diags`, and ensures exact consumption up to `raw.length() - AST_TRAILER_LEN`.
- **`decode_ast_with_header(raw Bytes, file_id UInt32) DecodedAst?`** & **`decode_ast(raw Bytes, file_id UInt32) Ast?`:** single SHA-256 pass (`decode_ast_header` + `decode_ast_verified`).

### 2. Header-only wave loading & parallel AST hydration (`tools/ms1/project/src/loader.ms`)

- Compute `intrinsic_mods := native_intrinsic_modules()` **once** outside the wave loop, and add `collect_intrinsic_specs(ast Ast, intrinsic_mods Map[String, String]) List[String]` (deduplicated in `1..ast.tags.length()` encounter order).
- **Pure `.msmod` content rule:** ALWAYS compute `collect_intrinsic_specs(pf.ast, intrinsic_mods)` for every cache miss regardless of `is_std` or `stdlib_root.is_empty()` and store it in `mod_log.miss_intrinsic_specs` (aligned with `miss_keys`/`miss_mod_indices`). Wave discovery still gates intrinsic loading on `if not is_std and not stdlib_root.is_empty()`. This guarantees `.msmod` bytes depend solely on `(compiler_id, source)` (safe under `MS_CACHE=verify` even if identical source exists under stdlib and user code) and avoids adding `@natives` to `tools/ms1/cli/ms.toml`.
- Extend `ModCacheConfig` with `defer_ast_decode Bool = false` and `ModCacheLog` with `miss_intrinsic_specs List[List[String]] = []` and `deferred_raw List[Bytes] = []` + `deferred_headers List[AstHeader] = []` (appended unconditionally 1:1 with `modules` whenever `defer_ast_decode` is true, with empty `Bytes()` for already-parsed/decoded/`@embed`/`read_error` modules so indices always align). Never use `defer_ast_decode` when `use_std_cache` is true.
- In `parse_file_worker`:
  - When `read_enabled` is true and `.msmod` exists:
    - If `defer_ast_decode` is true: call `decode_ast_header(cached_bytes)`. If valid and `not header.has_diags`, return `ParsedFile` with `ast: ast_new()`, `has_header: true`, `header`, `raw_msmod: cached_bytes`, `from_cache: true` (zero AST decode). If valid and `header.has_diags`, call `decode_ast_verified` (zero second SHA-256!).
    - If `defer_ast_decode` is false: call `decode_ast_with_header(cached_bytes, id)` (single SHA-256; carries `header.intrinsic_specs` so warm `ms check` also skips the 500k-node `NK_MEMBER` scan).
- Move `pf.raw_msmod` directly into `mod_log.deferred_raw` (no `Bytes.clone()`). If `not bad_files.is_empty()`, decode any deferred importer on demand before `find_import_span_for_dep` and clear `mod_log.deferred_raw[mi] = Bytes()`.
- Add `export fn has_module_cycle(graph ProjectGraph) Bool` matching `dfs_cycles`'s exact `is_stdlib` and bounds skips, and `export fn hydrate_deferred_asts(var graph ProjectGraph, var deferred_raw List[Bytes], deferred_headers List[AstHeader], max_workers Int = 8) Bool` (effect-free, moves per-worker `Bytes` out via `replace` with zero copies, decodes in parallel via `decode_ast_verified` on `Promise` workers with batch 0 on the calling thread, falls back to `parse(m.id, m.source)` on any unexpected `null`).

### 3. `.mslink` probe before AST hydration (`tools/ms1/cli/src/check_file.ms`)

- `load_graph_for_build` passes `defer_ast: true` when `cache.mode == CacheMode.On` (`check_input_with_entry` / `ms check` / `ms test` / `CacheMode.Verify` keep `defer_ast: false`).
- Append `deferred_raw List[Bytes] = []` and `deferred_headers List[AstHeader] = []` at the end of `LoadedGraph` with defaults so all existing positional constructors stay valid.
- In `finish_loaded_graph`: if `graph.problems.is_empty() and graph.diags.is_empty() and not has_module_cycle(graph)`, skip `collect_graph_diags` and keep ASTs deferred for `try_link_from_manifest`; otherwise hydrate first and run `collect_graph_diags` identically.
- In `check_loaded_graph`: if `loaded.deferred_raw` has deferred entries, call `hydrate_deferred_asts(graph, deferred_raw, loaded.deferred_headers)`, clear the raw buffer immediately so memory is freed before type checking, and report `  hydrate` when `MS_BUILD_TIMES=1`.
- When storing/verifying `.msmod` misses in `load_input_cached_full`, pass `mod_log.miss_intrinsic_specs[i]` to `encode_ast`.

## Alternatives considered

- **Stat/mtime shortcut for `.mslink` without reading sources:** Vulnerable to clock skew, coarse mtimes, branch switches, and GitHub Actions cache restores. Header-only `.msmod` v3 stays 100% content-addressed while cutting warm `load` by ~5–8×.
- **Separate `.msmeta` sidecar files:** Doubles cache file count, directory entries, stat/open syscalls, and LRU pruning complexity. Prefixing ~60–200 bytes onto `.msmod` v3 adds zero extra files or syscalls.
