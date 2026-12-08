# src/compiler/mir

MIR: the typed mid-level IR that lowering builds and the optimizer, emitter and linker consume. Passes
exchange a `MirModule` in memory; there is no text between them. Allowed includes: see `src/layers.txt`.

- `mir.h`: types, operations, functions, module declarations.
- `mir_module.c`: module construction, declarations, name lookup, release, interned type table and opcode table.
- `mir_builder.h`, `mir_builder.c`: builds a function; source variables become block parameters (Braun et al.).
- `mir_layout.h`, `mir_layout.c`: boxing of recursive types and the machine layout (leaves, alternative slots, closures, flags).
- `mir_analysis.h`, `mir_analysis.c`: ownership modes, terminator walks, predecessors, reverse post-order, dominators, bit sets, value ranges, framed values, and editing helpers.
- `mir_pass.h`, `mir_pass.c`: helpers shared by passes (extern declaration, plain memory, constructors, cancellation points). `mir_slot_scope.c`: block-confined stack slots, read by the emitter.
- `mir_desc.h`, `mir_desc.c`: how a type's descriptor is made (kind, size, inner types, slot glue, equality and hash).
- `mir_glue.h`, `mir_glue.c`, `mir_glue_emit.c`: the pass that makes drop, clone, slot, block, closure, deep-recursion, and JSON-tree glue functions (`mir_glue.c` plans demand/eligibility/tables; `mir_glue_emit.c` emits the builders).
- `mir_data.h`, `mir_data.c`, `mir_shape_table.c`: static data (descriptors, vtables, globals, unit blocks, long string literals, constant bytes and lists, shape tables) as symbols with relocations.
- `mir_tables.h`, `mir_tables.c`: the fault tables blob (functions, line ranges, inlined scopes, strings) the runtime reads, with the code-address relocations the back end fills.
- `mir_expand.h`, `mir_expand.c`: list checks and growth as explicit blocks; ownership shorthands as reads, drops and frees.
- `mir_print.h`, `mir_print.c`: the text form (`ms build --emit mir`), a dump only; passes exchange the in-memory module.
- `mir_persist.h`, `mir_persist.c`: persistent sets and maps of dense ids for the ownership passes. `mir_hash.h`, `mir_hash.c`: an arena-backed `uint64_t` map for the same passes.
- `mir_elab.h`, `mir_elab.c`, `mir_elab_state.c`, `mir_elab_emit.c`: drop elaboration. Reads the scope markers a Raw function carries, runs a move-state dataflow, and places the drops, closes and drop flags where each scope ends. Cancel exits are not ported yet.
- `mir_pipeline.h`, `mir_pipeline.c`: the passes between lowering and the emitter in order (prepare, op counts, finish, backend).
- `mir_verify*.c`, `mir_depth.c`: the verifier and the depth-guard pass.
- `mir_lower_ops.h`, `mir_lower_ops.c`: the last pass, turning clone and drop ops into plain calls and copies.
