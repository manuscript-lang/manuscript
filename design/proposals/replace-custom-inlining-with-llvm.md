# Replace custom MIR inlining with LLVM inlining

* Status: **Implemented** (2026-12-08, checked against `b9344cb9`; skeptical review: Revise — all 5 blocking findings addressed: sort-thunk specialization moved into `opt_sortgen.c`, unique compiler-reserved fast-path names + `opt_appendfast` guard, `with_avail` + explicit `MirTableInfo.first_body`, MIR-scope-aware `inlinedAt` extraction with `UINT16_MAX`/OOB guards, and bounded transitive `avail_funcs` excluded from `ref_funcs`)
* Authors: Antigravity
* Implementation: implemented on `remove-custom-inlining`
* Direction: remove custom MIR inlining (`opt_inline*.c`), use LLVM inlining in Release and no inlining in Cranelift Debug, and avoid correctness or performance regressions (owner, 2026-12-08)

## Summary

- **Problem**: `src/compiler/opt/opt_inline*.c` (~2,538 lines across 4 files) duplicates LLVM's inliner, devirtualizer, and closure/interface specializer in MIR because `emit_func.c` marks all user functions `noinline`, creating ongoing bugs and maintenance burden.
- **Change**: Delete all custom MIR inlining (`opt_inline*.c`), keep only non-inlining MIR passes (`opt_sortgen`, `opt_strip_depth`, `opt_remove_dead`), drop `noinline` in `emit_func.c`, emit `available_externally` for cross-CGU inlining in Release, and extract exact LLVM `inlinedAt` scope chains in `llvm_inproc.c` for fault traces.
- **Decision requested**: none (owner approved full removal of `opt_inline*.c`, no inlining in Cranelift Debug, and updating MIR-only fusion/closure `count-check` expectations).

## Motivation

- `src/compiler/emit/emit_func.c:592` emits `noinline` on every non-glue function so fault traces would not lose frames when LLVM inlined.
- To recover Release speed despite `noinline`, the compiler grew four custom MIR inlining files (`opt_inline.c`, `opt_inline_args.c`, `opt_inline_closure.c`, `opt_inline_iface.c` — 2,538 lines) plus `compact`/`inline_base` tuning (`mir.h:533`, `opt.h:13`).
- Custom MIR inlining has caused compile-time blow-ups (`the-inliner-does-not-peel-a-recursive-callee-from-outside-its-cycle.md`), closure-capture layout bugs, and ongoing maintenance friction with per-file compilation (`per-file-debug-compilation.md`).
- Cranelift (`cranelift-0.136.0-r5`, `src/compiler/emit_cl/cranelift.h`) compiles one function at a time and has no inter-function inliner; Debug builds do not need inlining.
- **Non-goals**: no language, syntax, or runtime ABI changes; no changes to `tools/ms1/`.

## Detailed design

1. **Remove custom MIR inlining, keep non-inlining passes (`src/compiler/opt/`, `src/compiler/mir/`, `src/cli/`)**:
   - Delete `opt_inline.c`, `opt_inline_args.c`, `opt_inline_closure.c`, and `opt_inline_iface.c` (and remove `opt_inline`, `opt_inline_always`, `MirModule.inline_base` + `mir_codec.c:470`, and `BackendOptions.compact`).
   - Extract the two non-inlining passes currently housed inside `opt_inline*.c` into `src/compiler/opt/opt_deadfn.c`:
     - `opt_strip_depth(MirModule *m)`: Tarjan SCC + cycle-breaker pass stripping `MOP_DepthEnter` from non-recursive functions (keeping `ML_IMPORT` conservative for per-file Debug builds).
     - `opt_remove_dead(MirModule *m)` + `opt_external_roots(const MirModule *m, bool *out)`: dead-function elimination and root marking (still used by `opt_range.c:586`).
   - Move sort-thunk specialization (without `opt_inline_at` — rewrite `MOP_CallInd` to direct `MOP_Call` and set `MSORT_SPECIALIZED`) into `opt_sortgen.c` so `opt_sortgen` remains active for `msrt_list_sort_ints` and specialized driftsort, with LLVM inlining the comparator into the thunk.
   - Run `opt_sortgen`, `opt_strip_depth`, and `opt_remove_dead` directly in `opt_pipeline.c:early_steps`.
   - Fast-path passes (`opt_appendfast`, `opt_viewfast`, `opt_pushreserve`, `opt_bytesfast`, `opt_strfast`, `opt_probe`) continue generating `MINL_ALWAYS` MIR helper functions (`mir_b_init_fast_path`): give them unique compiler-reserved names (`__ms_fast_<name>.<m->funcs.len>`) in `mir_builder.c:51` and skip `MINL_ALWAYS` functions in `opt_appendfast` so helpers never collide or double-wrap across passes. LLVM inlines them via `alwaysinline` in Release; Cranelift calls them directly in Debug.

2. **Enable LLVM inlining (`src/compiler/emit/emit_func.c`)**:
   - Replace `glue_inlinable(func, index) ? ") nounwind" : ") nounwind noinline"` (`emit_func.c:592`) with:
     - `func->inline_hint == MINL_NEVER` -> `) nounwind noinline` (preserves `mir_depth.c:229` `dp_split` `.body`).
     - `func->inline_hint == MINL_ALWAYS` -> `) nounwind alwaysinline` (inlines fast-path MIR helpers).
     - `func->inline_hint == MINL_AUTO` -> `) nounwind` (LLVM `default<O3>` cost model decides).
   - Keep `"frame-pointer"="non-leaf" "disable-tail-calls"="true"` so physical stack frames remain intact for fault unwinding.

3. **Exact `inlinedAt` fault traces after LLVM optimization (`src/compiler/llvm/llvm_inproc.c`, `src/compiler/emit/emit_debug.c`, `src/compiler/emit/emit.c`)**:
   - Currently `emit_debug.c:664` (`attribute_inlined_bodies`) guesses inline call sites from the preceding `.loc` line in linear assembly, which drops intermediate zero-instruction wrappers (e.g. `mid` in `tests/lang/faults/fault-trace-through-inlined-calls.ms`) and misattributes reordered cold fault blocks.
   - In `llvm_inproc.c`, immediately after `LLVMRunPasses(module, "default<O3>", ...)` and before `LLVMTargetMachineEmitToMemoryBuffer` (when `settings->assembly` is true and `settings->scope_base != 0`):
     - Walk every instruction in every defined function using verified LLVM-C `DebugInfo` APIs (`LLVMInstructionGetDebugLoc`, `LLVMDILocationGetInlinedAt`, `LLVMDILocationGetLine`, `LLVMDILocationGetColumn`, `LLVMDILocationGetScope`, `LLVMDIBuilderCreateDebugLocation`, `LLVMInstructionSetDebugLoc`).
     - For any instruction whose `DILocation` has `inlinedAt != NULL`, recursively intern `(orig_scope = column, parent_scope, call_line, parent_is_root)` into a deduplicated `LlvmInlinedScope` array (1-based IDs starting at `settings->scope_base + 1`, stopping once `UINT16_MAX` is reached and leaving `column = 0`) and rewrite the instruction's `DILocation` column to the interned scope ID while keeping `inlinedAt`.
   - Pass the `LlvmInlinedScope` array on `ObjectCode` (freed in `link_discard` on all paths) to `link_asm_tables_cgu`, which appends exact `MirScope` entries to `info->scopes` instead of running `attribute_inlined_bodies`:
     - Guard `orig_scope == 0 || orig_scope > info->nscopes` (leave as scope `0`).
     - For `parent_is_root`: normalize `parent_col >= info->first_body || parent_col == 0` to `0` (physical function body), preserving any physical MIR scope `< info->first_body`.
     - If `orig_scope < info->first_body` (a pre-existing MIR scope from `lower_default.c:323`), clone the owning function's body scope at `(parent, call_line)` and re-parent the MIR scope chain onto it so neither the callee nor the default-arg call line is lost.
   - Runtime `src/runtime/core/frames.c` (`MsTables` ABI 3) already walks arbitrary `parent` / `call_line` chains with zero runtime changes.

4. **Cross-CGU inlining in multi-CGU Release builds (`src/compiler/mirdata/mir_cgu.c`, `src/compiler/emit/emit.c`, `src/driver/cache_keys.c`)**:
   - Store `uint32_t first_body` explicitly on `MirTableInfo` (`mir_cgu.h`) and use `info->first_body + li` in `emit_debug.c:416` and `cl_module.c:575` instead of `nscopes - nfuncs + 1`.
   - Gate `MirCgu.avail_funcs` behind `bool with_avail` on `mir_cgu_plan_build` (true only for multi-CGU LLVM Release; false for Cranelift Debug so Debug cache keys stay isolated).
   - Collect referenced external functions that are `MINL_ALWAYS` or small non-`MINL_NEVER` definitions (`inst_count <= 60`), bounded by a visited set and a per-CGU instruction cap (e.g. 2,000 insts for non-`MINL_ALWAYS`; `MINL_ALWAYS` always included), plus their transitive `ref_funcs`/`ref_externs`/`ref_data`/`files`. Exclude `avail_funcs` from `cgu->ref_funcs` (no duplicate `declare` + `define available_externally`).
   - Append `avail_funcs` body scopes to `cgu->tables.scopes` after `first_body + nfuncs - 1`, emit them as `define available_externally hidden ...` in `emit_cgu` (with their `DISubprogram` and `body_scope`), and hash `avail_funcs` in `src/driver/cache_keys.c`.

5. **Verification & regression prevention**:
   - Run `ctest --preset ci`, `lint`, `repo-check`, `docs-check`, `conform`, `conform-release`, `count-check`, and `bench-gate` (`bench/perf/guards`) before and after.
   - Measure Release speed on `bench/perf/guards` and `bench/perf/iface` against `main` (`b9344cb9`) to verify no performance regressions.
   - Update only the `count-check` / `bench/perf/guards/baseline.json` expectations that strictly reflected MIR-only closure/chain fusion (`nonescaping_capture.ms`, `promise_wrapper_closure.ms`, `chain_fusion.ms`), with measured numbers in the commit/PR.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/opt/` | delete `opt_inline*.c`; add `opt_deadfn.c` (`opt_strip_depth`, `opt_remove_dead`, `opt_external_roots`); update `opt_pipeline.c`, `opt.h`, `opt_internal.h` | `ctest`, `conform`, `conform-release`, `count-check` |
| `src/compiler/mir/` | remove `MirModule.inline_base`; add `MirCgu.avail_funcs` in `mir_cgu.h`/`mir_cgu.c` | `ctest`, `conform-release` (`MS_UNITS=2`) |
| `src/compiler/llvm/` | extract exact `inlinedAt` scope table after `LLVMRunPasses` in `llvm_inproc.c` | `fault-trace-through-inlined-calls.ms` (Release) |
| `src/compiler/emit/` | drop `noinline` (keep for `MINL_NEVER`, `alwaysinline` for `MINL_ALWAYS`) in `emit_func.c`; emit `available_externally` in `emit.c`; use exact scopes in `emit_debug.c` | `conform-release`, `bench-gate`, `MS_UNITS=2` |
| `src/cli/` | remove `BackendOptions.compact`; hash `avail_funcs` in `cache_keys.c` | `ctest`, `cache_run`, `MS_CACHE=verify` |
| `tests/checks/ownership-counts/` & `bench/perf/guards/` | update MIR-only fusion/closure expectations if changed, with measured before/after | `count-check`, `bench-gate` |

## Alternatives considered

- **Do nothing**: keeps 2,538 lines of fragile custom MIR inlining, `noinline` on all user functions, and duplicate optimization logic.
- **Keep `opt_inline_always` in MIR only**: still requires keeping `opt_inline_at` (block/value/scope/debug-name splicer) in MIR; `alwaysinline` + `available_externally` lets LLVM handle it with zero MIR splicing.
- **Keep `attribute_inlined_bodies` assembly heuristic**: fails on multi-level inlining of empty wrappers like `mid` in `fault-trace-through-inlined-calls.ms` and breaks under LLVM basic-block reordering; reading `inlinedAt` directly from LLVM IR after `LLVMRunPasses` is ~100 lines and 100% exact.
