# Incremental per-file compilation cache for C and self-hosted compilers

* Status: **Stages 0–3 shipped in both C and Manuscript compilers** (2026-12-06; skeptical reviews applied across proposal and PRs #8296, #8300, #8305, #8316, #8321, #8323, #8325, and Stage 3b)
* Authors: Antigravity
* Implementation: Stages 0–3 landed in both C (`src/`, PRs #8296, #8300, #8325) and self-hosted Manuscript (`compiler/`, PRs #8305, #8316, #8321, #8323, and Stage 3b `.msmod` + `ms1` build-speed fixes); results recorded in `bench/perf/compile-time/results.md`
* Issue: #8021
* Supersedes: `design/proposals/incremental-builds.md` (targeted the deleted Rust crates)
* Direction: Implement in both C (`src/`) and Manuscript (`compiler/`) compilers; per-file (`.ms`) granularity everywhere (`build`/`run`/`test`/`bench`/`check`); workspace-local `.ms-cache/` (`MANUSCRIPT_CACHE_DIR` / OS user cache dir for standalone files outside any `ms.toml`); 1 `.o` per non-empty `.ms` file in Debug and Release; regular `.o` + binary `.msmod`; optimize for disk size and compile speed (owner direction, 2026-12-03 & 2026-12-06).

## Summary

- Problem: Every edit rebuilds all files from scratch in both C `ms` and self-hosted `ms1`.
- Change: Add a lock-free generation-scoped `.ms-cache/` store, `ms clean`, canonical symbols, per-file `.o` caching, and per-file `.msmod` frontend caching + LSP reuse across `src/` and `compiler/`.
- Status: All stages shipped and verified in both compilers with `MS_CACHE=verify` byte-identical checks across all platforms.

## Motivation

- **Measured C-compiler baseline (`bench/perf/compile-time/results.md:19-30`, commit `9f09fd55`, 122k-line / 1,001-file project, 4 cores):** Cold Debug 5.94 s (Cranelift 2.9 s = 52%), Release 41.07 s (LLVM 33.8 s = 91%). Every one-line edit paid a full cold build.
- **Verified self-hosted compiler scale (`9e94ea4b`):** `compiler/` is ~164k LOC across ~375 `.ms` files in 15 packages (`compiler/ms.toml`). Both C `ms` (`src/driver/pipeline.c`) and self-hosted `ms1` (`tools/ms1/cli/src/main.ms`) recompile every object from scratch on every `build`, `run`, `test`, and `bench`.
- **Verified LSP gap (`tools/ms1/lsp/src/analysis.ms:77-95`):** Every edit re-parses disk-loaded `@std/*` and re-checks the whole workspace.
- **Non-goals:** Remote/distributed caches (content-addressed keys leave room later); caching parsed ASTs separately on disk; syntax/language changes; regressing Release `bench/perf/` speed.

## Detailed design

One rule: **every cached artifact is a pure function of its canonical inputs (compiler/backend build ID, target, build options, and content hashes), never mtimes, absolute paths, or discovery order.**

### 1. Lock-free, generation-scoped `.ms-cache/` layout (shared by C and Manuscript)

Applies to every compilation command (`build`, `run`, `test`, `bench`, `profile`, and Stage 3 `check`). By default stored under `<workspace-root>/.ms-cache/` (enclosing workspace/project `ms.toml`, gitignored, wiped by `ms clean`), with standalone files outside any `ms.toml` using the OS user cache directory (`$XDG_CACHE_HOME/manuscript/cache`, `~/Library/Caches/manuscript/cache`, `%LOCALAPPDATA%\manuscript\cache`). Setting `MANUSCRIPT_CACHE_DIR` overrides all project, workspace, and standalone cache roots to one shared directory (useful in CI / GitHub Actions caches across independent sub-projects). **No shared mutable `index.bin`** so concurrent builds (`ms lsp` + `ms build` + parallel tests) cannot lose updates or corrupt state:

```text
.ms-cache/
  <compiler_id_16>/
    mod/<xx>/<key32>.msmod # binary per-file frontend artifact (Stage 3)
    obj/<xx>/<key32>.o     # regular native object file (uncompressed, passed straight to lld)
    obj/<xx>/<key32>.syms  # macOS only: tiny cached undefined Mach-O symbol list
```

- **Fast `compiler_id` & backend identity:** Read the running executable's embedded build ID (ELF `.note.gnu.build-id` / Mach-O `LC_UUID` / PE CodeView GUID, falling back to SHA-256 of the binary) — **never `MS_VERSION` alone**, since `MS_VERSION` stays constant during compiler development. Include `libLLVM` or `libcranelift` build ID only in `.o` keys for the backend invoked.
- **Native hashing & zero-copy `.o` hits:** Truncated 128-bit SHA-256 (32 hex chars; `src/base/sha256.h` in C, `@std/crypto/crypto.ms` in Manuscript). Keep `.o` files uncompressed so `lld` opens `<cache>/<id>/obj/<xx>/<key32>.o` directly by path with zero decompression or temp copies. Never store LLVM IR or CLIF text on disk.
- **Disk budget & generation pruning:** Default cap `512 MiB` (`MS_CACHE_MAX_MB`). When a new `<compiler_id_16>/` directory is created, eagerly prune older `<compiler_id_16>/` directories beyond the latest 2 (keeping `ms1`/`ms2` bootstrap and branch switches warm while preventing compiler edits from filling disk). When total bytes still exceed the cap, sweep least-recently-used entries (`mtime`) not referenced by the active build down to 80% of budget; ignore busy-file unlink errors (Windows sharing safety). Writes use temp-file + atomic rename; a read-only cache dir falls back to uncached.

### 2. Canonical identities, per-file CGUs, and multi-object emission

Both `src/` (`mir_name_symbols` `.%u`, `mird_name` `ms.<kind>.%u`, `emit_units.c` byte-midpoint splits) and `compiler/` (`MIR_TY_STRUCT_BASE + i`, `m{mi}__`, `@.desc_t.{ty}`, `ms_fn_{name}.{i}`, order-dependent `boxing.ms`) currently couple symbols and debug IDs to global discovery order.

- **Logical module identity & canonical symbols:** Identify modules by workspace-relative / package-qualified paths (`hir/src/check_expr.ms`, `@std/io/io.ms`), never OS paths. Derive private function, static-data, descriptor, and vtable symbols from content/canonical `(logical_mod, item, type_args)` hashes so unrelated edits never rename another module's symbols. Sort structs/enums canonically before `tools/ms1/mir/src/boxing.ms`.
- **Single-home ownership + sharded `mono` CGUs (prevents disk bloat and fan-out):**
  - Non-generic functions and concrete type glue/shapes live **once** in their declaring `.ms` file's `.o` (LLVM `hidden`; Cranelift `CL_EXPORT`, since `cranelift.h:97-100` has no hidden visibility).
  - Shared runtime/primitive descriptors and helpers live in a tiny `common_glue.o` (or C `data.o`).
  - Monomorphized generic instances, vtables, and composite descriptors are deduplicated into **K deterministic hash-sharded `mono` CGUs** (`hash(canonical_sig) % K`), never duplicated across every file's `.o`.
- **Self-contained unit IR/MIR & `MsTableSet` (ABI 4):** Each file CGU emits only the declarations, `EmitDebug` nodes (numbered locally from `!5`), and `MirTableInfo` scopes its own functions reference, plus its own `ms_tables_<unit_hash>` symbol. A tiny `tables_set.o` emitted at link time defines `ms_tables` (`MsTableSet` ABI 4, already joined by `src/runtime/core/frames.c:147,240-241`).
- **Multi-object linking & shim thread-safety:** Pass `@args.rsp` response files to `lld` when argument counts/lengths are large (avoids Windows 32 KiB CLI limits). On macOS, omit single-dir `-oso_prefix` stripping when `.o` files span cache shards (so `dsymutil` resolves absolute paths) and cache `.syms` beside `.o`. Pre-load `libLLVM` and `libcranelift` once on the main thread before spawning parallel workers (`llvm_inproc.c`, `cranelift_inproc.c`) and pass `"threads"="1"` to per-CGU Cranelift instances.

### 3. Debug vs Release pipelines (1 `.o` per file, C-parity Release speed)

- **Every `.o` key includes:** `compiler_id`, backend build ID, target triple, build level (`Debug`/`Release`/`MinSizeRel`), `--tests`/`--bench`, `--static`, `MS_DROPS`/`MS_POISON_SLOTS`/`MS_WIDE_LEAVES`/`MS_COUNT_OPS`, and the canonical unit payload (with line/offset spans).
- **Debug (Cranelift):** Each non-empty `.ms` file (plus data/mono/tables units) compiles independently in parallel with `threads="1"` and is cached by its canonical MIR slice before invoking Cranelift.
- **Release / MinSizeRel (LLVM):** Keep a single `internal`-linkage fast path below the 128 KiB function-IR threshold (preserving LLVM IPSCCP specialization; `design/wiki/compiler/release-builds-keep-functions-internal-so-llvm-can-specialize-them.md`), still caching its `.o`. Larger programs run cross-module MIR inlining + `available_externally` small/hot glue, emit 1 self-contained CGU per non-empty `.ms` file in parallel, and cache each `.o` by post-opt canonical IR hash.

### 4. Binary `.msmod` frontend cache and sound early cutoff (Stage 3, gated)

Gated on measured warm-edit frontend cost after `#7826` and Stages 1–2. Every `.ms` file (including disk-loaded `@std/*` in `compiler/`) separates pre-check `input_hash` (file bytes, manifest `[aliases]`/`[dependencies]`/`[effects]`/`[embed]` + assets/`ms.lock`, directives, imports' `api_hash`es) from post-check `api_hash` (exported signatures, all fields + defaults, `is_data`/`is_opaque`, `close`/`to_json`, modes, extern status metadata, exported constants/generics, inferred `purity`, and transitive `may_park` from `tools/ms1/own/src/park.ms:97-144`). Two-section `.msmod`: uncompressed Section 1 (`api_section`) + packed SoA Section 2 (`impl_section`, optional level-1 DEFLATE when <80% raw, including mono/vtable/shape demand set and cached diagnostics). `compiler/lsp` reuses the same in-memory `ModuleSummary` cache.

### 5. Controls and verification

- `MS_CACHE=off` (or `0`): disables cache reads/writes (default in fixed-point `tools/bootstrap.ms` checks).
- `MS_CACHE=verify`: compiles anyway and fails on any byte mismatch against a cached entry.
- `MS_BUILD_TIMES=1`: prints per-phase times and cache hit/miss counts (reuses existing `src/base/clock.c:40` env var in both compilers).
- `ms clean`: removes the enclosing `.ms-cache/` directory.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/base/cache.{h,c}`, `compiler/cache` | Generation-scoped store, build-ID `compiler_id`, atomic writes, LRU sweep, `MS_CACHE` | `base_cache` C unit test + `compiler/cache` `.ms` tests: keys, verify, corrupt, read-only, pruning |
| `src/compiler/mir`, `src/compiler/emit{,_cl}`, `src/cli` | Canonical symbols, per-file self-contained LLVM & Cranelift CGUs, `MsTableSet` ABI 4, `.o` cache, `ms clean` | `ctest`, `ms_lint`, `conform`, `MS_CACHE=verify`, edit-rebuild benchmark |
| `src/compiler/link`, `compiler/link` | `@args.rsp` response files, multi-dir macOS `dsymutil`/`.syms` | Multi-object link on Linux, macOS, Windows (`ci.yml` `platforms: all`) |
| `compiler/{hir,mir,own,opt,emit,emit_cl,cli,lsp}` | Matching canonical symbols, sorted `boxing.ms`, dylib preload + `threads="1"`, per-file CGUs, `.o` cache, `ms clean`, `MS_BUILD_TIMES`, gated `.msmod` | `selfhost-check`, `MS_CACHE=verify`, `bench/perf/` Release parity |

## Alternatives considered

- **Do nothing:** Every one-line edit rebuilds all ~164k lines of `compiler/` in both C `ms` and `ms1`.
- **Per-package `.o` cache only:** Editing 1 file in `hir` or `tooling` rebuilds 50–90 files and breaks Manuscript's 1-file-per-module boundary.
- **Shared `index.bin` metadata file:** Risks concurrent lost updates and Windows unlink/rename sharing errors; generation-scoped `<compiler_id_16>/` dirs stay lock-free.
- **Cache LLVM IR / CLIF text or patch Cranelift `define_function_bytes`:** IR text wastes 5–10× disk space; per-CGU Cranelift `.o` files work with existing `cranelift.h` (`threads="1"`).

## Stages

1. **C cache store + `ms clean` + `lld` `@args.rsp` + C `.o` cache (PR 1a):** `src/base/cache`, `ms clean`, response-file linking, `.o` cache wired into `src/driver/pipeline.c` (both LLVM and Cranelift). Gate: `ctest`, `lint`, `repo-check`, `conform`, `MS_CACHE=verify`.
2. **C canonical symbols + per-file LLVM & Cranelift CGUs (PR 1b):** Stable content/path symbols in `mir_tables.c` & `mir_data.c`, self-contained per-file LLVM IR + unit-local `EmitDebug`/`MirTableInfo`, per-file Cranelift CGUs + `MsTableSet` ABI 4. Gate: 1-file edit hits unaffected `.o`s in Debug & Release; `MS_CACHE=verify` byte-identical; `bench/perf/` within 2%.
3. **Manuscript compiler (`compiler/`) cache store + `ms clean` + `MS_BUILD_TIMES` + per-file multi-object `.o` cache (PR 2a/2b):** Matching `compiler/cache`, canonical symbols, sorted `boxing.ms`, main-thread preload + `threads="1"`, per-file LLVM/Cranelift CGUs, `@args.rsp`, `.o` cache across `build`/`run`/`test`/`bench`. Gate: `selfhost-check` no regressions, `MS_CACHE=verify` byte-identical, `ms2 == ms3`.
4. **Binary `.msmod` frontend cache + LSP reuse (PR 3, gated on measurements + `#7826`):** Two-section `.msmod` with `input_hash`/`api_hash` (`may_park` + mono demand set) and LSP session cache. Gate: body edit skips downstream checking; `MS_CACHE=verify` byte-identical.
