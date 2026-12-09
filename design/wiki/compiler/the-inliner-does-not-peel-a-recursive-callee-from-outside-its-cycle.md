# The C compiler uses LLVM inlining, not a custom MIR inliner

Verified (2026-12-08): custom MIR inlining (`opt_inline*.c`) was removed from the C compiler (`design/proposals/replace-custom-inlining-with-llvm.md`). `emit_func.c` keeps `noinline` only for `MINL_NEVER` (`mir_depth.c` `.body`) and emits `alwaysinline` for `MINL_ALWAYS` fast-path helpers (`mir_b_init_fast_path`); Cranelift Debug builds do not inline.

- **Exact fault traces**: `llvm_inproc.c` walks `DILocation` `inlinedAt` chains right after `LLVMRunPasses` (`default<O3>`) and encodes interned scope IDs in `.loc` columns; `emit_debug.c` (`append_llvm_scopes`) turns them into ABI 3 `MirScope` entries (preserving pre-existing MIR scopes from `lower_default.c`).
- **Cross-CGU Release inlining**: `mir_cgu.c` populates bounded `avail_funcs` (`MINL_ALWAYS` and small `<= 60` inst callees) and `emit_mem.c` emits read-only vtables as `available_externally`, so LLVM inlines and devirtualizes across file CGUs.
- **Fast-path helpers**: `mir_b_init_fast_path` generates unique `__ms_fast_<name>.<id>` names, and any helper returning a borrowed pointer/view (`opt_probe.c` `PA_ADDRESS`, `opt_strfast.c` `string_view_value`) must set `ret_view = true` so `opt_lastuse` does not drop the owner before the view is read.
- Historical note: the self-hosted `tools/ms1/` inliner still runs in MIR and must not peel a recursive callee from outside its cycle (#7587).
