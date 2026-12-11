# Compiler backend decoupling and pipeline unification

* Status: **Implemented** (2026-11-29, checked at `70c8647e`; skeptical review rejected `compiler/mir_prep`, moving `package_*` into `compiler/project`, and a combined `src/driver` layer — applied all findings into the two-stage design below)
* Authors: Antigravity
* Implementation: #7419 (`arch/backend-layer-cleanup`), `arch/unify-compiler-pipelines`
* Direction: Keep the C compiler for the next few releases while removing real cross-layer leaks and duplicated pipelines (`src/layers.txt`) without adding unnecessary layers or touching `compiler/own` / `src/runtime/std` before self-hosting (owner direction, 2026-11-29).

## Summary

- Problem: `compiler/emit_cl` reaches sideways into `compiler/emit`, `compiler/link` owns LLVM object generation and carries a dead `compiler/emit_cl` edge, and `cli`/`tooling` duplicate frontend check+own and MIR lowering pipelines.
- Change: Extract MIR-free `compiler/llvm`, move shared MIR table/debug/symbol helpers to `compiler/mir` and LLVM object generation to `compiler/emit`, then deduplicate frontend check and MIR emit pipelines in place.
- Decision requested: Approve the two-stage cleanup and `src/layers.txt` boundary tightening.

## Motivation

- **Sideways `emit_cl -> emit` leak and duplicated terminator helpers (verified):** `src/compiler/emit_cl/cl_func.c:6-7`, `cl_cx.h:12`, and `cl_emit.h:11` include `compiler/emit` for `EmitTableInfo`, `emit_debug_scalar`, and `emit_edge_count`/`emit_edge` (the last two in `src/compiler/emit/emit_term.c:79-97` duplicate `mir_term_ntargets` in `src/compiler/mir/mir.h:562` and `mir_term_target_const` in `src/compiler/mir/mir_analysis.h:29`). `src/compiler/emit_cl/cl_module.c:7` has a dead `#include "compiler/emit/emit.h"`.
- **Misplaced LLVM object generation and dead link edges (verified):** `src/compiler/link/` owns `object.{h,c}`, `llvm_inproc.{h,c}`, `asm_scan.{h,c}`, and `asm_tables.{h,c}`, forcing `compiler/link` to depend on `compiler/mir`, `compiler/emit`, and an unused `compiler/emit_cl` (`src/layers.txt:16`, `cmake/targets/compiler.cmake:84`). Meanwhile `cmake/targets/cli.cmake:10` relies on that dead `ms_link -> ms_emit_cl` edge to link `ms`.
- **Duplicated frontend check+own pipelines (verified):** Three call sites repeat `ms_project_load -> ms_check_graph* -> ms_own_check` (`src/tooling/checked_input.c:124-135`, `src/cli/check_command.c:233-243`, `src/cli/fmt_labels.c:40-44`), forcing `src/cli/` to depend directly on `compiler/own` and leaving `check_command.c` without `MsStdCache` reuse across multi-target / `--watch` checks.
- **Duplicated MIR emit pipeline and internal header leak (verified):** `src/cli/emit_command.c:23-43` repeats `ms_lower_* -> mir_pipeline_prepare -> mir_optimize` from `src/driver/backend.c:14-27`. `src/cli/init_command.c:11` includes `compiler/project/project_internal.h` solely for `ms_project_quote`.
- **Non-goals:** No language, CLI, diagnostic, ABI, or runtime behavior changes; no `compiler/mir` split (`mir_json_tree` is shared across `lower` and `mir_shape_table`); no moving `cli/package_*` into `compiler/project` (keeps `compiler/project` free of `<uv.h>` and git subprocesses behind `MsRemote`); no combined `src/driver` (avoids dragging backend libs into `ms_lsp` and respects `ms_runtime_paths.h`).

## Detailed design

### Stage 1: Backend boundary cleanup (`compiler/llvm`, `compiler/mir`, `compiler/emit`, `compiler/emit_cl`, `compiler/link`)
- **Delete duplicate edge helpers:** Remove `emit_edge_count` and `emit_edge` from `compiler/emit/emit_term.c` and `emit_func.h`; use `mir_term_ntargets` (`mir.h`) and `mir_term_target_const` (`mir_analysis.h`) in both `emit` and `emit_cl`.
- **Consolidate shared MIR backend metadata in `compiler/mir/mir_tables.{h,c}`:** Move `EmitTableInfo`/`emit_table_info` (from `emit/emit_tables.{h,c}`), `emit_name_symbols` (with `MIR_ENTRY_SYMBOL`, from `emit/emit_entry.c`), and `emit_debug_scalar` (from `emit/emit_debug.c`) into `compiler/mir/mir_tables.{h,c}`, where `mir_fault_tables` already lives for both backends.
- **Extract MIR-free `src/compiler/llvm/` (`ms_llvm`):** Move `llvm_inproc.{h,c}` from `compiler/link/` into `compiler/llvm/` (`base abi` only). Shared by LLVM object generation (`compiler/emit`), Linux glibc stubs (`compiler/link/glibc_stubs.c`), and `driver/pipeline.c`.
- **Make `compiler/emit` and `compiler/emit_cl` symmetric peers:** Move `object.{h,c}`, `asm_scan.{h,c}`, and `asm_tables.{h,c}` from `compiler/link/` into `compiler/emit/`. Keep `emit_host_triple`/`emit_host_windows` private to `compiler/emit/`. Delete dead `#include "compiler/emit/emit.h"` in `emit_cl/cl_module.c`.
- **Tighten `src/layers.txt` and CMake:**
  - `compiler/llvm: base abi`
  - `compiler/emit: base abi compiler/mir compiler/llvm`
  - `compiler/emit_cl: base abi compiler/mir` (drops `compiler/emit`)
  - `compiler/link: base abi compiler/llvm` (drops `compiler/mir`, `compiler/emit`, `compiler/emit_cl`)
  - Add `ms_emit_cl` and `ms_llvm` explicitly to `cmake/targets/cli.cmake`.

### Stage 2: In-place pipeline deduplication and encapsulation cleanup
- **Single checker options entry point:** Add `MsCheckOptions` (`lazy_std`, `all_std`, `std_cache`) and `ms_check_graph_with` in `compiler/check/{program.h,check.c}` (existing 1-line helpers delegate to it).
- **Single frontend check+own path:** Extend `tooling/checked_input.{h,c}` (fixing include guard `MS_CLI_CHECKED_INPUT_H` -> `MS_TOOLING_CHECKED_INPUT_H`) with `ms_checked_input_check_unit` (`ms_names_init[_over] -> ms_project_load -> ms_check_graph_with -> ms_own_check`) and route `cli/check_command.c` (reusing `MsStdCache` for non-`--std` multi-file / `--watch` runs) and `cli/fmt_labels.c` through it. Remove `compiler/own` from `cli` in `src/layers.txt` and `cmake/targets/cli.cmake`.
- **Single MIR emit pipeline:** Add `ms_backend_mir` in `cli/backend.{h,c}` and call it from `cli/emit_command.c`, dropping `compiler/lower`, `compiler/mir`, and `compiler/opt` includes from `emit_command.c`.
- **Close `_internal.h` leak:** Declare `ms_project_quote` in `compiler/project/edit.h` and remove `#include "compiler/project/project_internal.h"` from `cli/init_command.c`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/{llvm,mir,emit,emit_cl,link}` | Extract `llvm`; move shared MIR table/debug/symbol helpers to `mir`; move LLVM object gen to `emit`; drop dead/sideways deps | `ctest --preset ci`, `lint`, `conform`, `dist-check`, `ci.yml` (`platforms: all`) |
| `src/compiler/{check,project}`, `src/tooling`, `src/cli` | Unify `ms_check_graph_with`, check+own path, `ms_backend_mir`, expose `ms_project_quote`; drop `compiler/own` from `cli` | `ctest --preset ci`, `lint`, `repo-check`, `docs-check`, `conform`, `count-check` |
| `src/layers.txt`, `src/OWNERS`, `cmake/targets/*`, docs | Update layer rules, CMake targets, and architecture docs | `cmake --build --preset ci --target lint`, `make verify` |

## Alternatives considered

- **Do nothing:** Keeps `emit_cl -> emit`, dead `link -> emit_cl`, misplaced LLVM object code in `link`, 3 duplicated check+own loops, 2 duplicated MIR pipelines, and `init_command.c -> project_internal.h`.
- **Add `compiler/mir_prep`, move `cli/package_*` into `compiler/project`, and add a combined `src/driver` (original draft):** Rejected by skeptical review — `mir_prep` creates a `mir_json_tree` cycle with no deduplication, moving `package_*` leaks `<uv.h>` and git subprocesses into pure `compiler/project`, and a combined `driver` drags backend libraries into `ms_lsp` and conflicts with `ms_runtime_paths.h`.
- **Add an outer `MsSession` wrapper in `tooling`/`driver` for incremental compilation:** Rejected by skeptical review — real incremental compilation belongs inside `compiler/project/load.c` (per-file AST cache) and `compiler/check/check.c` (module summaries), not an outer wrapper; deferred to a dedicated incremental-frontend proposal.

## Stages

1. **PR 1 (`arch/backend-layer-cleanup`):** Backend boundary cleanup (`compiler/llvm`, `mir_tables`, `emit`, `emit_cl`, `link`), gated by `ctest --preset ci`, `lint`, `conform`, and `ci.yml` (`platforms: all`).
2. **PR 2 (`arch/unify-compiler-pipelines`):** Frontend check+own and MIR emit pipeline deduplication, `MsStdCache` reuse in `ms check`, and `project_internal.h` cleanup, gated by `ctest --preset ci`, `lint`, `repo-check`, `docs-check`, `conform`, and `count-check`.
