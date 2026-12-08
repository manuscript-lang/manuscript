# src/compiler/mir

MIR: the typed mid-level IR that lowering builds and the optimizer, emitter and linker consume. Passes
exchange a `MirModule` in memory; there is no text between them. Allowed includes: see `src/layers.txt`.

- `mir.h`: types, operations, functions, module declarations, text dump (`mir_print_*`), JSON tree ctor.
- `mir_internal.h`: shared declarations across `compiler/mir/` (passes, glue, descriptors, data internals, dense maps, verifier context).
- `mir_module.c`: module construction, declarations, name lookup, release, interned type table and opcode table.
- `mir_builder.h`, `mir_builder.c`: builds a function; source variables become block parameters (Braun et al.).
- `mir_layout.h`, `mir_layout.c`: boxing of recursive types and the machine layout (leaves, alternative slots, closures, flags).
- `mir_analysis.h`, `mir_analysis.c`: ownership modes, terminator walks, predecessors, reverse post-order, dominators, bit sets, value ranges, framed values, and editing helpers.
- `mir_pass.h`, `mir_pass.c`: helpers shared by passes (extern declaration, plain memory, constructors, cancellation points). `mir_slot_scope.c`: block-confined stack slots, read by the emitter.
- `mir_glue.c`, `mir_glue_emit.c`: the pass that makes drop, clone, slot, block, closure, deep-recursion, and JSON-tree glue functions (`mir_glue.c` plans demand/eligibility/tables; `mir_glue_emit.c` emits the builders).
- `mir_data.h`, `mir_data.c`, `mir_shape_table.c`: descriptor planning, descriptors, vtables, globals, unit blocks, long string literals, constant bytes and lists, and shape tables as symbols with relocations.
- `mir_cgu.h`, `mir_cgu.c`: per-file CGU partitioning, fault tables blob (`msrt_start`), trace metadata, and debug scalar info. `mir_symbols.c`: canonical order-independent symbol naming.
- `mir_expand.c`: list checks and growth as explicit blocks; ownership shorthands as reads, drops and frees.
- `mir_print.c`: the text form (`ms build --emit mir`), a dump only; passes exchange the in-memory module.
- `mir_persist.c`: persistent sets and maps of dense ids and arena-backed `uint64_t` hash maps for ownership passes.
- `mir_elab.h`, `mir_elab.c`, `mir_elab_state.c`, `mir_elab_emit.c`: drop elaboration. Reads the scope markers a Raw function carries, runs a move-state dataflow, and places the drops, closes and drop flags where each scope ends. Cancel exits are not ported yet.
- `mir_pipeline.h`, `mir_lower_ops.c`: pipeline driver (`prepare`, `finish`) and final lowering pass turning clone/drop ops into plain calls and copies.
- `mir_verify.h`, `mir_verify*.c`, `mir_depth.c`: the verifier and the depth-guard pass.
