# Stage 4: Core MIR Trivial-Op Removal & Backend Consolidation

* Status: **Approved** (2026-12-08, checked against `f70d49fc`; skeptical review passed after dropping `MirInst.flags` arithmetic/list collapse, keeping `UDivChk`/`URemChk` in backends, adding `OptViewAt` borrow/length and verifier rules, fixing `Slot(MI_INT)` and 3 `emit/` bug-fix specs, and sizing all 27 merged backend files `<= 770` lines)
* Authors: [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented (Stage 4 of [c-compiler-line-budgets.md](c-compiler-line-budgets.md))
* Extracted from: [c-compiler-line-budgets.md](c-compiler-line-budgets.md)
* Direction: keep in-process LLVM Release + Cranelift Debug, zero feature/diagnostic/benchmark regressions, Linux/macOS/Windows parity, and `ms_lint` 1,000-line file cap (Chinmay).

## Summary

- Problem: 149 `mir_ops.def` ops include trivial aliases, `ClosureNew` couples `MirGlue` across backends, and backends span 63 files with 3 bugs.
- Change: Remove 10 trivial ops, expand `NarrowChk`/div/`ClosureNew` post-opt, splice phis, fix 3 bugs, consolidate 63->27 files.
- Decision: Approved (`MOP_Slot(MI_INT)`, `149 -> 139` ops, `63 -> 27` files).
- Constraint: Preserve 100% of diagnostics, Debug Cranelift parity, Windows/macOS builds, and `<= 1%` Release Callgrind delta.

## Motivation

- **Baseline (`f70d49fc`):** `src/compiler/mir/mir_ops.def:2-150` defines 149 `MirOp`s; `src/compiler/emit/` (37 files, 8,049L) and `src/compiler/emit_cl/` (26 files, 4,850L) remain the last unconsolidated C compiler subsystems (63 files, 12,899L).
- **Trivial/post-opt bloat:** Ten opcodes (`TypeFill`, `ListFillU`, `F32Round`, `PtrNull`, `PtrIsNull`, `UICmp`, `OptViewAt`, `OptAddr`, `BytesPush`, `StrByte`) add boilerplate across `mir/`, `opt/`, and both backends with zero semantic value.
- **`MirGlue` backend coupling:** `MOP_ClosureNew` is the sole consumer of `const MirGlue *glue` and `cx->framed` in `emit/`, `emit_cl/`, `mir_cgu`, and `cli/cache_keys`.
- **Three verified `emit/` bugs:**
  - `pointer_op` (`emit_checked.c:308-315`) rejects `MOP_Free` with `imm.tag != MI_NONE` before `emit_record.c:429-434` runs.
  - `free_header` (`emit_record.c:342`) calls `@msrt_free(i64)` against `declare void @msrt_free(ptr)` (`emit_decl.c:34`).
  - `fault_exit` (`emit_checked.c:41`) omits `|| block->term.a.nargs != 0` (`cl_checked.c:17`), risking invalid LLVM phi predecessors.
  - Variadic C `Float32` arguments (`arg >= def->nfixed`) are not promoted to `double` across `emit_call.c:464-472,563-571` and `emit_c_call.c:49,295-303` (`cl_call.c:341`).
- **Non-goals:** Collapsing `IAddChk..URemChk`/`ListGetU`/`ListAddrU` via `MirInst.flags` (skeptical review found near-zero net LOC savings and high `opt/` pattern risk), removing `UDivChk`/`URemChk`, expanding stack-allocated ops (`List*`/`Iface*`/`StrBytes`/`ClosureCap`), or deleting `mir_codec.c` (`build-cache-redesign.md:28`).

## Detailed design

### Remove 10 trivial/dead `MirOp`s (`149 -> 139`)

- **`TypeFill` & `ListFillU` (2 removed):** Stop rewriting to them in `mir_lower_ops.c:88,190` (`TypeSet`/`ListSetU` lower identically after `Drop`).
- **`F32Round` (1 removed):** Delete from `lower_expr.c:421` and backends (`emit_scalar.c:56-64` and `cl_scalar.c:43-45` already round every `Float32` op).
- **`PtrNull` & `PtrIsNull` (2 removed):** Allow `MK_PTR` with `imm.i == 0` in `mir_verify_types.c:99` (`MOP_IConst`), update `mir_builder.h:252-253` (`IConst 0` typed `MIR_PTR`, `ICmp MCC_EQ`), and update callers.
- **`UICmp` (1 removed):** Extend `MirCc` with `MCC_ULT..MCC_UGE` on `MOP_ICmp`.
- **`UICmp` safety checks:** Range-check `MOP_FCmp` (`im->a <= MCC_GE`) and `MOP_ICmp` (`im->a <= MCC_UGE`) in `mir_verify_types.c:111,295`; update `mir_cc_holds`/`negated`/`swapped` (`mir.h`), `mir_print.c`, `opt_simplify_fold.c`, `opt_range_prove.c`, `opt_range_eval.c` (`rg_refine_ucmp`/`rg_refine_select`), and `opt_sortgen.c`.
- **`OptViewAt` & `OptAddr` (2 removed):** Replace with `MOP_Conv`; allow `PTR <-> boxed MK_OPT` in `mir_verify_types.c:290`.
- **`OptViewAt` ownership & range invariants:** Update `mir_analysis.c:16` (`result_is_borrow`) to return `true` when `MOP_Conv` yields `MK_OPT`, and add `MOP_Conv -> MK_OPT` to `opt_range_len.c:374` (`rl_keeps_length`).
- **`BytesPush` (1 removed):** Inline 9 lines of Core MIR directly in its sole caller `opt_bytesfast.c:108-121`; update `opt_strfuse.c:75` (`MOP_BytesPush` -> `MOP_PtrStoreU`).
- **`StrByte` (1 removed):** Replace `lower_native.c:570` and `opt_strfast.c:28` with 3-line helper `mir_b_str_byte` (`StrData + PtrAdd + PtrLoadU[1]`); remove `emit_call.c:321-323`.

### Post-opt expansion (`NarrowChk`, `SDivChk`, `SRemChk`, `ClosureNew`) & `MirGlue` severance

- **Cold fault attribute (`emit_decl.c:101`):** Emit `" cold nounwind"` in `declare_extern()` when `def->role == MR_POSTS_FAULT`.
- **Unconditional division/narrowing (`mir_expand.c`):** Expand `MOP_NarrowChk`, `MOP_SDivChk`, and `MOP_SRemChk` even when `checks == false` (`drop_overflow_checks` leaves them intact), keeping `UDivChk`/`URemChk` in backends.
- **`NarrowChk` expansion:** Compute `mir_narrow_range(MIR_INT, res_ty, &lo, &hi)`, test unsigned range (`ISub(x, lo) <=u (hi - lo)`), `guard` -> `msrt_post_int_range()`, then emit `MOP_Conv` to `res_ty`.
- **`SDivChk` dual-fault expansion:** Check `b == 0 -> msrt_post_div_zero()`, then `a == lo && b == -1 -> msrt_post_int_range()` (when `mir_sized_result_range`) else `a == INT64_MIN && b == -1 -> msrt_post_div_overflow(a, b)`, supporting `site != NULL` with `more = 2` (2 checks + `join_at`), then plain `MOP_SDiv`.
- **`SRemChk` expansion:** Check `b == 0 -> msrt_post_rem_zero()`, then `m = (b == -1)`, `d = Select(m, 1, b)`, `r = MOP_SRem(a, d)`, `Select(m, 0, r)`.
- **`MOP_Slot(MI_INT)` primitive:** Extend `MOP_Slot` to accept `MI_INT` (unzeroed `align 16` byte slot) and guard all readers (`mir_verify_types.c:137`, `mir_slot_scope.c:73` skip pooling, `mir_depth.c:176`, `opt_fuse.c:313`, `emit_call.c:187,291`, `emit_memory.c:268` skip `memset`, `cl_mem.c:93` `align 4` & skip `cl_fill`).
- **`ClosureNew` expansion (`mir_lower_ops.c`):** Allow `PTR -> MK_FN` in `MOP_Conv` (`mir_verify_types.c:290`), expand `ClosureNew` in `lower_function` between `drop_empty_framed_closures` and `lower_inst` (`mir_lower_ops.c:383-403`), and drop `const MirGlue *glue` and `cx->framed` from `emit/`, `emit_cl/`, `mir_cgu.*`, and `cli/cache_keys.*`.

#### O(N) LLVM phi splicing, 3 `emit/` bug fixes, & `63 -> 27` file consolidation

- **Phi splicing (`emit_func.c`):** Track `cur_block`/`cur_index`/`cur_part` on `EmitCx` (dropping `EmitSite *`); record `phi_pos[b]` right after `"b%u:\n"` for non-entry, non-forwarded blocks with non-wide params and `last[b] = cur_part` at block end, then splice `emit_phis` in one O(N) forward copy before `emit_forward_copies`.
- **Deletes piece counting:** Removes `count_pieces`, `emit_pieces`, `emit_record_pieces`, and `emit_call_splits`.
- **3 `emit/` fixes:** `pointer_op` returns `false` on `MOP_Free` with `imm.tag != MI_NONE` (`emit_checked.c:308-315`) + `inttoptr` before `@msrt_free(ptr)` (`emit_record.c:342`); `fault_exit` adds `|| block->term.a.nargs != 0` (`emit_checked.c:41`); variadic `Float32 -> double` across `emit_call.c:464-472,563-571` and `emit_c_call.c:49,295-303`.
- **Consolidate `emit/` (`36 -> 14`, all `<= 770L`, after folding `emit_task.c` in Stage 1):** `emit.h` (`+object.h`), `emit_cx.h` (merged internal headers), `emit.c` (`+emit_entry,object,decl,hints`), `emit_func.c` (`+term`), `emit_ops.c` (`scalar+checked`), `emit_mem.c` (`memory+leaf+data`), `emit_values.c` (`record+option`), `emit_containers.c` (`list+string+closure+iface`), `emit_call.c`, `emit_c_call.c`, `emit_passes.c` (`narrow+dead`), `emit_wide.c`, `emit_copies.c`, `emit_debug.c` (`debug+asm_scan+asm_tables`).
- **Consolidate `emit_cl/` (`26 -> 13`, all `<= 770L`):** `cl_emit.h`, `cl_cx.h` (`+cl_func.h`), `cranelift.h`, `cranelift_inproc.{h,c}`, and `cranelift_shim.{h,c}` (all 5 kept separate so `libms_cranelift_shim.a` stays independent of `mir` for `tools/ms1`), `cl_module.c` (`+data,tables`), `cl_func.c` (`+cell,branch`), `cl_ops.c` (`scalar+checked`), `cl_mem.c` (`mem+leaf+list+string`), `cl_values.c` (`record+option+closure+iface`), `cl_call.c` (`call+c_call`).
- **External updates & savings:** `src/cli/pipeline.c` and `src/cli/cache_keys.h` drop `object.h` (`src/cli/backend.c` keeps `cranelift_inproc.h`); `emit_task.c` + consolidation cut **36 files** (`63 -> 27`) and **~550–800 net LOC**.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/mir/` | `-10` ops, `NarrowChk`/`SDivChk`/`SRemChk` & `ClosureNew` expand, `Slot(MI_INT)` | `ctest --preset ci` (`mir_*`) |
| `src/compiler/lower/`, `opt/` | Remove `F32Round`/`BytesPush`/`StrByte`/`OptViewAt`; update `MirCc` & range/len | `MS_OPT_VERIFY=1`, `make count-check` |
| `src/compiler/emit/`, `emit_cl/` | O(N) phi splicing, 3 bug fixes, drop `MirGlue`/expanded ops, `63 -> 27` files | `make conform`, `conform-release`, `memcpy-check` |
| `src/cli/`, `cmake/`, `design/` | Update 3 CLI headers & `cache_keys`; update budget/wiki docs | `cmake --build --preset ci --target lint`, `repo-check` |

## Alternatives considered

- **Collapse checked arith/list ops via `MirInst.flags`:** Skeptical review showed near-zero net LOC and ~180–280L of high-risk `opt/` flag guards across CSE/fold/range/fusion/narrowing.
- **Unify `emit/` + `emit_cl/` via a 45-method `compiler/be` vtable first:** Deferred; adds ~2.5k+ lines of adapter/vtable scaffolding and risks LLVM `last_def`/TBAA regressions before shrinking MIR.
- **Expand `List*`/`Iface*`/`ClosureCap`/`StrBytes` post-opt:** Destroys `!tbaa !900002`, breaks `emit_entry_assume` (`workers` +46.5%), or forces un-SROA'd stack slots in Cranelift Debug.

## Stages

Single consolidated PR in 3 commits: (1) O(N) phi splicing, 3 `emit/` fixes, fold `emit_task.c`, remove 10 trivial ops; (2) post-opt expand `NarrowChk`, `SDivChk`, `SRemChk`, `ClosureNew` + sever `MirGlue`; (3) consolidate `emit/` (`36 -> 14`) & `emit_cl/` (`26 -> 13`) + docs/wiki.

Gated on `ctest --preset ci`, `ms_lint`, `make repo-check`, `make conform`, `make count-check`, `MS_OPT_VERIFY=1`, `MS_CACHE=verify`, Release perf baseline comparison (`<= 1%` Callgrind `Ir` delta), and `ci.yml` (`platforms: all`).
