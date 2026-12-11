# Per-file independent Debug compilation (`lower -> opt -> emit_cl`)

* Status: **Implemented** (2026-12-08, checked against `f401ded4`; skeptical review: Revise — all 6 blocking findings addressed: generic-body + `ret_borrowed` cache keys, sequential `ms_lower_file` + parallel `opt/emit`, vtable slot `nmethods + 3` with module-qualified `type_id`, conservative `ret_view` on `ML_IMPORT`, unmangled `ML_IMPORT` + module-qualified external names, and seeding guards)
* Authors: Antigravity
* Implementation: this PR
* Direction: sub-second incremental 1-line edit builds, simpler 1-file-per-CGU architecture, zero slowdown to compiled programs, fewer PRs (owner, 2026-12-08)

## Summary

- **Problem**: Even with `.msmod` and `.msown` hitting 284/285 modules on a 1-line edit to `tools/ms1/cli/ms.toml`, Debug `ms build` still lowers, optimizes, and partitions one whole-program `MirModule` (~8.5 s in `lower` + `opt` + `emit`), keeping 1-line Debug rebuilds at ~10–12 s.
- **Change**: Compile each user `.ms` file independently (`lower -> opt -> emit_cl -> .o`) in multi-unit Debug builds, checking the `.o` cache *before* lowering using `(mod_key, own_key, dep_generic_bodies, dep_ret_borrowed)` so unchanged files do zero lowering, zero optimization, and zero emission.
- **Decision requested**: none (private compiler pipeline & `.ms-cache/` layout; zero language, ABI, or compiled-program behavior changes; Release stays whole-program LLVM `-O3`).

## Motivation

Measured on `tools/ms1/cli/ms.toml` (285 modules, `ci` preset, 2-core Linux VM, `f401ded4`):

- `ms check` on a 1-line interior edit (`lexer.ms`) is **941 ms** (`load` 257 ms, `check` 554 ms with 284/285 hit, `own` 130 ms with 284/285 hit).
- Yet `ms build --build-type Debug` on the same 1-line edit still pays whole-program `lower` (~1.05 s) + whole-program `opt` (~7.4 s) + CGU planning/hashing before discovering 302/303 `.o` files were cached.
- **Why Debug only (not Release ThinLTO) in this PR**: Release ThinLTO has five verified blockers (`emit.c` scans `.s` `.loc` directives for fault tables, `emit_func.c:592` emits `noinline` on all user functions, macOS `link_hosts.c:157` parses Mach-O `.o` to synthesize `.tbd` SDK stubs, Windows uses MinGW `lld -flavor gnu`, and `llvm_inproc.c` lacks bitcode output). Debug (Cranelift) emits native `.o` files directly across Linux, macOS, and Windows with zero linker blockers.
- **Non-goals**: no change to Release builds, `--emit mir/ir`, or `MS_UNITS=1`; no change to language semantics or Debug allocation counts (`count-check` 210/210 stays green).

## Detailed design

1. **Vtable identity by module-qualified 64-bit hash (`mir.h`, `lower_conv.c`, `mir_data.c`, `emit_cl/cl_values.c`, `emit/emit_containers.c`)**:
   - Cranelift `CL_PREEMPTIBLE` emits strong global symbols (`STB_GLOBAL`), not weak/COMDAT. The only static-data pointer-identity check in the compiler/runtime is `MOP_IfaceIs` (`cl_values.c:575`, `emit_containers.c:226`).
   - Add `uint64_t type_id` to `MirVtable`, computed in `lower_conv.c` as the first 8 bytes of `SHA-256("ms-vt-id-v1", qual_type(iface), qual_type(receiver))` where `qual_type` encodes `module.id` + `sym->name` recursively for all type arguments (preventing collisions between `a.Item` and `b.Item`).
   - Append `type_id` at vtable slot `nmethods + 3` (`(vtable->nmethods + 4) * 8` bytes, preserving payload size at slot `nmethods + 2`).
   - `MOP_IfaceIs` loads slot `nmethods + 3` from the interface's vtable pointer and compares against the 64-bit immediate `type_id`.
   - Every per-file `.o` emits all its own static data (`descs`, `shapes`, `vtables`, `units`, `strings`, `blobs`), stdlib helpers, generics, closures, thunks, and drop/clone glue as `CL_LOCAL` — zero duplicate symbols on ELF, Mach-O, and COFF, and no `__ms_common` CGU.

2. **Deterministic module-qualified external names & `ML_IMPORT` (`mir.h`, `mir_symbols.c`, `lower_func.c`, `cl_module.c`)**:
   - Add `ML_IMPORT` to `MirLinkage` (`mir.h:286`). Update `mir_symbols.c:411` to keep both `ML_EXPORT` and `ML_IMPORT` unmangled.
   - In per-file mode (`Lower.only_module`), every non-generic user function or method (`ms_check_is_user_module`, `nargs == 0`, `sym->var_count == 0` / `entry->variables.len == 0`) gets a deterministic linker name: `<name>.<16-hex SHA-256("ms-ext-fn-v1", module_id, qual_receiver_type, name)>` (collision-free even for `var` methods on `a.Item` vs `b.Item` in the same file).
   - If `target->module == only_module`: lower the body and mark `ML_EXPORT` (keeps cross-module callers, inlined defaults/constants, and `impl` dispatch linked, and roots it for `opt_inline_remove_dead` / `opt_entry_ranges`).
   - If `target->module != only_module`: emit an `ML_IMPORT` declaration stub (0 blocks) in `reserve()`, setting `func.loc.file`, `func.ret_borrowed`, and conservatively `func.ret_view = true` whenever `func.ret != MIR_VOID && !mir_ty_is_scalar(func.ret)` (sound for `opt_lastuse`).
   - Generics, stdlib functions (`module >= user_modules`), lambdas, vtable thunks, and glue stay `ML_INTERNAL` (`CL_LOCAL`), lowered on demand into each file that uses them (preserving `opt_inline`/`strfuse` and `count-check`).

3. **Soundness of interprocedural passes with `ML_IMPORT` (`mir_verify.c`, `mir_pass.c`, `mir_depth.c`, `opt_inline.c`, `emit.c`, `cl_module.c`)**:
   - `mir_verify.c:391`: allow `blocks.len == 0` when `linkage == ML_IMPORT`.
   - `mir_parking_funcs` (`mir_pass.c:164`): initialize `parks[fi] = true` for `ML_IMPORT` so `opt_unwind_sites` never folds away cancellation/fault checks across cross-file calls.
   - `mir_depth_mark` (`mir_depth.c`) and `il_strip_depth` (`opt_inline.c:666`): treat direct calls to `ML_IMPORT` as potentially recursive/indirect so cross-file mutual recursion keeps `MOP_DepthEnter`.
   - `emit_hint_pure` (`emit.c:80`): return `false` immediately when `blocks.len == 0`.
   - `cl_module.c`: in per-file mode (`per_file = true`, `export_all = false`), emit `ML_EXPORT`/`entry` as `CL_EXPORT`, `ML_INTERNAL` functions and all `MirDataSym`s as `CL_LOCAL`, and `ML_IMPORT` (`blocks.len == 0`) as `CL_IMPORT`.

4. **Per-file lowering, sound cache-before-lower keys, and race-free parallelism (`lower.h`, `lower_func.c`, `opt_pipeline.c`, `driver/backend.c`)**:
   - `ms_lower_file(program, module, is_entry, out_mir, error)`: seeds all non-generic, non-external, non-bodiless, non-deferred, non-empty-body functions and methods of `module` (plus `main.entry` if `is_entry`), then runs `lower_pending`.
   - Per-file `.o` cache key (computed *before* lowering; falls back to whole-program path if any module lacks `has_mod_key` or `has_own_key`, or for `tests`/`bench` in Stage 1):
     - `SHA-256("ms-file-obj-v1", mod_key[m], own_key[m], dep_generic_bodies[m], dep_ret_borrowed[m], compiler_id, cranelift_id, triple, is_entry, unchecked, count_ops, wide_leaves, poison_slots, opt_config)`.
     - `dep_generic_bodies[m]` hashes the source bytes of all generic function/method bodies across `m`'s transitive dependency closure (so editing a generic body in `B` invalidates `A.o` without invalidating `.msmod`).
     - `dep_ret_borrowed[m]` hashes the `borrows_result` bits of all non-generic functions/methods across `m`'s transitive dependency closure (so flipping `ret_borrowed` in `B` invalidates `A.o`).
   - **Race-free execution**: look up all `user_modules` in `.ms-cache/obj/` first; run `ms_lower_file` **sequentially** for misses only (1 file on a 1-line edit ≈ 3–5 ms; avoids unsynchronized `MsCheckProgram`/`MsTyTable` mutations); then run `mir_pipeline_prepare -> mir_optimize(single_thread) -> mir_pipeline_finish -> mir_pipeline_backend -> clx_emit_cgu` in parallel across CPU cores (hoisting `opt_pass_off_load()` and `verify_each_step` once before the parallel loop).
   - Emit the tiny `tables_set.o` listing each file's `ms_tables_<16hex>` and link with `lld`. `MS_CACHE=verify` runs every file through the per-file pipeline and verifies byte equality against the cached `.o`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/mir/mir.h`, `mir_verify.c`, `mir_pass.c`, `mir_depth.c`, `mir_data.c`, `mir_symbols.c` | `ML_IMPORT`, unmangled `ML_IMPORT`, sound `parks`/`depth`, vtable `type_id` at slot `nmethods + 3` | `ctest`, `conform` |
| `src/compiler/opt/opt_inline.c`, `opt_pipeline.c`, `opt.h` | treat `ML_IMPORT` as cyclic in `il_strip_depth`, thread-safe single-worker `mir_optimize` | `ctest`, `conform`, `count-check` |
| `src/compiler/emit/emit.c`, `emit_containers.c`, `src/compiler/emit_cl/cl_module.c`, `cl_values.c`, `cl_emit.h` | guard `emit_hint_pure`, vtable `type_id` in `MOP_IfaceIs`, per-file `CL_EXPORT`/`CL_LOCAL`/`CL_IMPORT` | `ctest`, `conform` |
| `src/compiler/lower/lower.h`, `lower_internal.h`, `lower_func.c`, `lower_conv.c` | `ms_lower_file`, `ms_lower_file_dep_hashes`, module-qualified `type_id` and external names | `ctest`, `conform`, `count-check` |
| `src/compiler/own/own_cache.c`, `src/compiler/check/program.h` | save `own_key[32]` + `has_own_key` on `MsModuleInfo` | `cache_run` |
| `src/driver/backend.c`, `driver/pipeline.c`, `cmake/CacheRun.cmake` | per-file Debug driver with cache-before-lower + `MS_CACHE=verify` + tests | `cache_run`, `MS_CACHE=verify`, `conform` |

## Alternatives considered

- **Do nothing**: 1-line Debug edits on `ms1` stay ~10–12 s because whole-program `lower` + `opt` runs on all 285 modules before CGU cache lookup.
- **Parallelize `ms_lower_file` across cores**: requires locking/cloning `MsTyTable`, `MsNames`, and `MsArena` across ~187 mutation sites for negligible gain on 1-line edits (1 miss = ~5 ms).
- **Include Release ThinLTO in the same PR**: blocked by assembly-scanned fault tables, `noinline`, macOS Mach-O `.tbd` stub scanning, and Windows MinGW `lld`; keeping Release untouched preserves C-equivalent Release speed with zero risk.
