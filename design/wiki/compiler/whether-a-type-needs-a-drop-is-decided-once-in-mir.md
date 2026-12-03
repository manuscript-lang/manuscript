[Wiki](../index.md) › [Compiler](index.md)

# Whether a type needs a drop is decided once in MIR

Decision (Chinmay, 2026-12-03): flow decides when a value dies; how it dies (drop and copy glue) is specified in MIR once, not written per backend ([proposal](../../proposals/drop-glue-in-mir.md)).

Verified (2026-12-03): the backend walk `type_needs_drop` stopped at depth 16 and answered `false`, so a record nested deeper leaked. `compiler/mir/src/needs_drop.ms` replaces it with a fixed point over records and enums (`mark_owners`, stored in `MirModule.owns_structs` and `owns_enums`); a chain of 40 records and a cycle through optionals are decided exactly (`needs_drop_test.ms`). A module whose table was not marked is computed on demand, which is correct but slow, so `lower_hir` marks it and `optimize_mir` must copy the fields (it builds `MirModule` by listing them).

Two mistakes the same work found, now checked by `tools/compiler-rules.ms` in `make repo-check`: two `MOP_*` with one number (`MOP_VALUE_COPY` and `MOP_LIST_NEW_CAP` were both 140, so a backend's second `if op ==` never ran), and generated IR calling `@malloc` or `@free` where the runtime's `msrt_alloc` and `msrt_free` own the block.

Apply when: adding a type kind that owns heap data (give it a base case in `owns_under`), adding a `MOP_*` (pick an unused number), or writing a drop in a backend (do not; extend the MIR glue).
Evidence: `compiler/mir/src/needs_drop.ms`, `compiler/mir/src/needs_drop_test.ms`, `tools/compiler-rules.ms`.
Verify: `ms test compiler/mir/ms.toml --filter needs_drop`; `ms run tools/repo-check.ms`.
