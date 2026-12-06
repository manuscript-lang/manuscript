[Wiki](../index.md) › [Compiler and build](index.md)

# Debug frames are allocas plus one spill per cross-block value

Verified (LLVM Debug & Release, `src/stdlib/data/toml.mn` and `yaml.mn`): Debug frames grow with uncolored cross-block spills and per-site allocas. Debug builds default to Cranelift (`src/compiler/emit_cl/`) when `libcranelift` is present, while the LLVM Debug pipeline runs `sroa,early-cse,simplifycfg,instcombine<no-verify-fixpoint>,sroa,simplifycfg` + `llc -O1 -regalloc=basic -enable-misched=0`.

- **Storage sharing & copy forwarding:** The emitter shares call result areas, non-borrowing call argument copies, and disjoint address-taken slots (`mir_slot_ranges`, `mir_cell_conflicts`), and `emit_copies.c` strips/restores `, !dbg` to fold identity copies and `inttoptr`/`ptrtoint` casts.
- **Wide values & stack checks:** Values above 4 leaves (`MS_WIDE_LEAVES`) in Debug or 16 leaves in Release stay in `%cell<K>` memory (`design/proposals/wide-values-in-memory.md`). Functions whose frame bound exceeds `DP_STUB_FRAME` (16 KB) emit a stack-check stub before zeroing slots (`mir_depth_lower` runs after `expand` and `glue`).
- **In-place `var` values:** Mutable `var` locals and parameters live in frame/caller cells (`fn_closing_param`, `fn_bind_closing_in`); multi-leaf fields after sub-word fields fall back to take/put when unaligned (`field_cell_exact` in `lower_field.c`). Measure LLVM frames with `llc -print-after=prologepilog -filter-print-funcs=<fn>`.

Apply when: changing `emit_frame_slots`, `mir_cell_conflicts`, `mir_depth_lower`, `lower_field.c`, or `mir_field_offset`.
Evidence: `src/compiler/emit/`, `src/compiler/mir/`, `src/compiler/lower/lower_field.c`.
Verify: `make docs` (exercises `mir_field_offset` via `docgen`) and `mn test --build-type Debug` on `toml`/`yaml` fixtures.
