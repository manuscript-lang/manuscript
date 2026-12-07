# MIR-keyed Release CGU cache and parallel LLVM IR emission in `ms1`

* Status: Approved (2026-12-06; base `bb4592c6`; independent skeptical design review applied — all 6 soundness gaps and 2 parallel/tables traps fixed)
* Authors: Antigravity
* Implementation: `compiler/mir`, `compiler/emit`, `compiler/cli` (`ms1`, this PR)

## Summary

- **Problem:** Even though Stage 4a (`.mslink`, PR #8350) cut zero-edit `ms1` Release builds of 164k-line `tools/ms1/cli/ms.toml` to **0.52 s**, a *1-file body edit* in Release still spends **6.33 s** in single-threaded `emit_llvm_cgus` emitting ~50 MiB of LLVM IR for all 296 CGUs before discovering that 295 of 296 `.o` files are already cached in `.ms-cache/obj/`.
- **Change:** Decouple `__ms_common` from worker IR emission via one shared descriptor collector (`collect_worker_td_types`), fix canonical ABI/sort-order gaps (`c_struct`, `c_abi`, `vtable_thunks`, sorted `@.sortcmp.*`), compute canonical MIR-based per-CGU cache keys (`llvm_common_key_indexed`, `llvm_cgu_key_indexed`, `tables_set_key_with_id`) BEFORE emitting LLVM IR, skip IR emission completely for cached CGUs, and emit missed worker CGUs in parallel across bounded worker `Promise`s.
- **Decision:** Mirror the proven Cranelift Debug architecture (`tools/ms1/cli/src/main.ms:675-765`) for LLVM Release so 1-file Release edits skip ~99% of LLVM IR emission (~6.33 s -> ~0.15 s) and cold Release IR emission scales across cores (~2x on 2 cores, ~5-6x on 8 cores).

## Motivation

- **Measured on `tools/ms1/cli/ms.toml` (~164k lines, 291 user / 339 total modules, 297 CGUs, 2-core Linux amd64, `bb4592c6`):**
  - Cold/1-file-edit Release phases: `load` 202 ms, `check` 1,014 ms, `own` 1,141 ms, `lower` 381 ms, `opt` 2,634 ms, `verify` 160 ms, **`codegen` (`emit_llvm_cgus`) 6,328 ms (54% of all compiler CPU time!)**, `object` (1-2 misses) ~1.5 s, `link` 266 ms.
- **Root causes:**
  1. `tools/ms1/cli/src/main.ms:1157` calls `emit_llvm_cgus(mir, plan)` for ALL CGUs up front because keys were hashed from emitted LLVM IR text (`llvm_object_key_with_id(..., ir)`).
  2. `emit_llvm_cgus` (`tools/ms1/emit/src/emit_llvm.ms:6769`) runs a sequential loop `for ci in 1..plan.cgus.length()` on 1 core and accumulates `all_referenced_tds` across workers before emitting `__ms_common`.
- **Non-goals (next PRs):** parallelizing `own`/`opt` and per-module early-cutoff skipping of `check`/`own`/`lower`/`opt`.

## Detailed design

### 1. Decouple `__ms_common` & fix emitter order-independence (`compiler/mir`, `compiler/emit`)

- **Canonical ABI completeness (`tools/ms1/mir/src/cgu.ms`):** include `st.c_struct` in `canon_ty_rec` (so `c_sig_needed` / `is_c_struct` ABI changes invalidate keys).
- **Deterministic `@.sortcmp.*` order (`tools/ms1/emit/src/emit_llvm.ms`):** sort matched `(bare_sym, et)` pairs by `bare_sym` in `emit_sort_thunks` instead of emitting in global `module.list_elems` order.
- **Shared descriptor collector (`collect_worker_td_types` in `tools/ms1/emit/src/emit_llvm.ms`):** one function scans `module.funcs` for the exact four worker-CGU descriptor sources (`MOP_VALUE_COPY`, `MOP_BOX_COPY_DEEP`, `MOP_ENV_CLONE` gated on `type_needs_drop`, and described-native `MOP_CALL` `collection_desc_type` / `described_type`), returning deduplicated `List[UInt32]` type IDs sorted alphabetically by `cgu_type_desc_sym`. Both `emit_common_cgu_ir` and `llvm_common_key_indexed` call it — zero key/emitter drift, zero worker coupling, and no spurious `__ms_common` bloat or invalidation on ordinary `T?`/`T!` locals.
- **Export per-CGU helpers in `tools/ms1/emit/src/emit_llvm.ms`:** `LlvmCguShared` + `prepare_llvm_cgu_shared(module, plan)` (precomputes `EmitCtx`, `dbg_on`, `prelude_table`, `base_declared`, `sym_to_fidx`, and `boxed_ifaces`), `emit_llvm_common_cgu_ir(shared, module, plan)`, `emit_llvm_worker_cgu_ir(shared, module, cgu)`, and `emit_llvm_tables_set_ir(table_syms)` (including CGU 0, gated on `dbg_on`). Keep `emit_llvm_cgus(module, plan)` delegating to them.

### 2. Sound MIR-based Release CGU keys (`tools/ms1/cli/src/cache_keys.ms`)

Fix `push_struct` (`st.c_struct`), `push_fn_sig_{indexed,interned}` (`f.c_abi`), and `cranelift_common_key_indexed` (`mir.vtable_thunks`), and add two Release keys reusing `CguKeyIndex`:

- **`llvm_common_key_indexed(idx, compiler_id, llvm_lib_id, triple, pipeline, opt_level, mir, plan)`** (`"ms1-llvm-common-v1"`):
  - Hashes compiler/backend/target/pipeline/opt_level, `uses_runtime`, `c_abi`, `dbg_on`, `plan.main_idx`, `plan.cgus[0].table_symbol`, `plan.struct_ir_names`, `plan.enum_ir_names`, all `structs`/`enums`, collection/promise/result tables, `error_struct_ty`, `native_failure_ty`, `boxed_opts`, `owns_structs`, `owns_enums`, `fn_arg_is_word`, `fn_param_counts`, sorted `described_natives`, sorted `vtable_thunks` (with canonical `plan.fn_symbols`), all function signatures/symbols/presence, `collect_worker_td_types(mir, plan)`, and scanned vtables, shapes, and JSON tree constructors.
- **`llvm_cgu_key_indexed(idx, compiler_id, llvm_lib_id, triple, pipeline, opt_level, mir, plan, cgu)`** (`"ms1-llvm-cgu-v1"`):
  - Hashes compiler/backend/target/pipeline/opt_level, `uses_runtime`, `c_abi`, `dbg_on`, `cgu.name`, `cgu.table_symbol`, `error_struct_ty`, `native_failure_ty`, `cgu_fn_symbol_by_name(plan, "__fn_slot_drop")`.
  - Hashes `cgu.local_files` (`source_files[gfi]`, `display_source_file`, `source_line_starts[gfi]`), plus any unmapped `f.span.file` (e.g., synthetic file `0` read by `DebugMeta.alloc_sp` when `dbg_on`, hashing `source_line_starts` only when `start > 0` so glue CGUs stay cached across line edits in `main.ms`).
  - Hashes `cgu.used_structs` (`struct_keys`, `struct_ir_names`, `owns_structs`, `struct_needs_drop`, interface `__iface_drop_<si>` & `iface_methods`), `cgu.used_enums` (`enum_keys`, `enum_ir_names`, `owns_enums`, `enum_needs_drop`), `cgu.ref_funcs`, and `cgu.func_indices` (canonicalized MIR bodies, including `f.tail_callee == cid` and `described_kinds(mir, "msstd_json_parse_tree")` on `is_json_tree` `MOP_CALL`).
- **`tables_set`:** reuse `tables_set_key_with_id(compiler_id, llvm_lib_id, triple, "llvm", table_syms)` over **all** `plan.cgus` (including CGU 0) when `dbg_on`.

### 3. Probe-first & parallel worker IR emission (`tools/ms1/cli/src/main.ms`)

1. Build `plan := build_cgu_plan(mir, true)` and `CguKeyIndex`.
2. Compute MIR keys for CGU 0, CGUs `1..N`, and `tables_set`, and probe `cache_lookup` in `CacheMode.On`.
3. Only for missed CGUs: prepare `LlvmCguShared` once, emit CGU 0 if missed, emit missed worker CGUs in bounded parallel `Promise` batches (running batch 0 on the calling thread and spawning `workers - 1` `Promise`s passing `shared` + only the worker's `List[MirCgu]` slice — never full `plan` — with `workers = min(avail, 8, misses / 8)` for `misses >= 16` so small edits pay zero `MirModule.clone()` overhead), and emit `tables_set` if missed.
4. Compile missed IRs via `compile_llvm_ir_batch`, verify byte-for-byte in `MS_CACHE=verify`, store in `obj/`, link, and run `finish_link_manifest`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/mir/src/cgu.ms` | Include `st.c_struct` in `canon_ty_rec` | `compiler/mir` tests |
| `tools/ms1/emit/src/shape.ms` | Add `has_boxed_index`, `boxed_ifaces`, and `emit_ctx_multi_indexed` to `EmitCtx` | `compiler/emit` tests |
| `tools/ms1/emit/src/emit_llvm.ms` | Sort `emit_sort_thunks`; add `collect_worker_td_types`; deterministically register module type tables in `emit_common_cgu_ir`; export `LlvmCguShared` & per-CGU emit helpers | `compiler/emit` tests + `MS_CACHE=verify` |
| `tools/ms1/cli/src/cache_keys.ms` | Fix `c_struct`/`c_abi`/`vtable_thunks`; add `llvm_common_key_indexed` & `llvm_cgu_key_indexed` | `tools/ms1/cli/src/cache_keys_test.ms` |
| `tools/ms1/cli/src/main.ms` | Probe MIR keys before emitting LLVM IR; emit missed worker CGUs in parallel | 1-file edit & cold benchmarks (`MS_BUILD_TIMES=1`), `MS_CACHE=verify` |

## Alternatives considered

- **Only parallelize `emit_llvm_cgus` while still hashing IR text:** Still wastes ~3.2 s (2 cores) emitting 295 unchanged CGUs on every 1-file Release edit; MIR-keyed skip cuts that to ~0.15 s while parallelizing cold builds too.
- **Do nothing:** Every 1-file Release edit on `tools/ms1/cli/ms.toml` keeps paying 6.33 s of wasted LLVM IR emission.
