# src/compiler/mir

MIR: the typed mid-level IR that lowering builds and the optimizer, emitter and linker consume. Passes
exchange a `MirModule` in memory; there is no text between them. Allowed includes: see `src/layers.txt`.

- `mir.h`: types, operations, functions, module declarations, text dump (`mir_print_*`), JSON tree ctor.
- `mir_internal.h`: shared declarations across `compiler/mir/` (passes, elaboration state, dense maps, verifier context).
- `mir_module.c`, `mir_builder.h`: module construction, declarations, name lookup, release, interned type/opcode tables, pass helpers, and the Braun-et-al. SSA function builder.
- `mir_layout.h`, `mir_layout.c`: boxing of recursive types, machine layout (leaves, alternative slots, closures, flags), C struct ABI classification (`mir_c_abi.h`), and backend layout queries.
- `mir_analysis.h`, `mir_analysis.c`: ownership modes, terminator walks, predecessors, reverse post-order, dominators, bit sets, value ranges, framed values, call graph / depth cycle breakers, editing helpers, MIR verifier (`mir_verify_module`), and text dump (`mir_print_*`).
- `mir_data.h`, `mir_data.c`, `mir_cgu.h`, `mir_cgu.c`: static data symbols, descriptors, vtables, shape tables, canonical symbol naming, fault tables, and per-file CGU partitioning.
- `mir_pipeline.h`, `mir_elab.c`, `mir_elab_emit.c`, `mir_expand.c`, `mir_glue.c`: MIR pipeline (`prepare`, `finish`), drop elaboration, safety/list/string-join/ownership expansion, drop/clone/closure/JSON glue generation, and op lowering.
- `mir_pass.h`: shared pass, ownership, backend queries, glue table (`MirGlue`), and MIR verifier declarations.
