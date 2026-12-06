[Wiki](../index.md) › [Compiler and build](index.md)

# Per-file CGUs need order-independent symbols and keys

Verified: both C `ms` (`src/compiler/mir/mir_cgu.c`, `src/cli/cache_keys.c`) and self-hosted `ms1` (`compiler/mir/src/cgu.ms`, `compiler/cli/src/cache_keys.ms`) split builds into `__ms_common`, one worker CGU per canonical `.ms` file, hash-sharded glue CGUs, and an ABI 4 `MsTableSet` aggregator so unaffected `.o` files cache-hit across edits and module reordering.

- **No raw indices in symbols or keys**: derive cross-CGU names (`ms_fn_*`, `ms_td_*`, `ms_vt_*`, `ms_sh_*`, `ms_jtc_*`, `ms_drop_*`, `.sortcmp.*`, `.enum_unit.*`) and `boxing` tie-break order from canonical source paths and structural type keys. Keep `Set[T]` (`Set(...)`) distinct from `Map[T, Bool]` (`M(...)`) in structural keys, sharing `MsTypeDesc` only in descriptor symbols.
- **Canonical file buckets and synthetic spans**: key worker CGU buckets by `canonical_source_path` (the same stdlib file can appear under both `@std/...` and a filesystem path) and filter synthetic `Span(0, 0, 0)` out of CGU `local_files` so file 0 does not leak into every CGU.
- **Cross-CGU data and Cranelift `__ms_common`**: export shared descriptors (including `Promise[T]`'s `error_struct_ty`), vtables (`MOP_IFACE_BOX`, `MOP_IFACE_IS`, `__itext_`), shapes, and JSON tree constructors (`NS_TREE_CTOR`) from `__ms_common`. Do not eagerly declare unused `CL_LOCAL` helpers in Cranelift `__ms_common` (violates ELF `.symtab` `sh_info`).
- **Build ID and `EmitCtx` borrows**: link executables with `--build-id=sha1` so `compiler_id` changes on every compiler rebuild while `MS_VERSION` stays fixed. Keep `EmitCtx.plan` non-optional so emitter helpers borrow `ctx.plan` directly rather than cloning `MirCguPlan` per lookup.

Apply when: adding MIR ops, runtime descriptors, vtable slots, glue functions, or emitter/cache-key changes in either `src/` or `compiler/`.
Evidence: [incremental-cache.md](../../proposals/incremental-cache.md), [mir_cgu.c](../../../src/compiler/mir/mir_cgu.c), [cgu.ms](../../../compiler/mir/src/cgu.ms), [cgu_test.ms](../../../compiler/mir/src/cgu_test.ms), [cache_keys_test.ms](../../../compiler/cli/src/cache_keys_test.ms).
Verify: `MS_CACHE=verify` passes on a multi-file build in Debug and Release, and editing one file hits every unaffected worker CGU (`cgu_test.ms`, `emit_test.ms`, `emit_cl_test.ms`, `cache_run`).
