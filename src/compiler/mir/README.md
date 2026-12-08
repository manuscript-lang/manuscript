# src/compiler/mir

MIR: the typed mid-level IR that lowering builds and the optimizer, emitter and linker consume. Passes
exchange a `MirModule` in memory; there is no text between them. Allowed includes: see `src/layers.txt`.

- `mir.h`: types, operations, functions, module declarations, text dump (`mir_print_*`), JSON tree ctor.
- `mir_internal.h`: shared declarations across `compiler/mir/` (passes, elaboration state, dense maps, verifier context).
- `mir_module.c`: module construction, declarations, name lookup, release, interned type/opcode tables, and pass helpers (`mir_call_temps_shared`, extern/fault queries, cancellation points).
- `mir_builder.h`, `mir_builder.c`: builds a function; source variables become block parameters (Braun et al.).
- `mir_layout.h`, `mir_layout.c`: boxing of recursive types, machine layout (leaves, alternative slots, closures, flags), C struct ABI classification (`mir_c_abi.h`), and backend layout queries.
- `mir_analysis.h`, `mir_analysis.c`: ownership modes, terminator walks, predecessors, reverse post-order, dominators, bit sets, value ranges, framed values, and editing helpers.
- `mir_pass.h`: pass interface declaring shared pass, ownership, and backend queries.
- `mir_glue.c`: planning and emission for drop, clone, slot, block, closure, deep-recursion, and JSON-tree glue functions.
- `mir_data.h`, `mir_data.c`: descriptor planning, descriptors, shape tables, vtables, globals, unit blocks, long string literals, constant bytes and lists as symbols with relocations.
- `mir_cgu.h`, `mir_cgu.c`: per-file CGU partitioning, fault tables blob (`msrt_start`), trace metadata, and debug scalar info. `mir_symbols.c`: canonical order-independent symbol naming.
- `mir_expand.c`: list checks and growth as explicit blocks; ownership shorthands as reads, drops and frees.
- `mir_print.c`: the text form (`ms build --emit mir`), a dump only; passes exchange the in-memory module.
- `mir_codec.h`, `mir_persist.c`: persistent module encoding/decoding (`mir_codec.h`), dense ID sets/maps, and arena-backed `uint64_t` hash maps for ownership passes.
- `mir_elab.c`, `mir_elab_emit.c`: drop elaboration (move-state dataflow over Raw scope markers and placement of drops, closes, and drop flags).
- `mir_pipeline.h`, `mir_lower_ops.c`: pipeline driver (`prepare`, `finish`) and final lowering pass turning clone/drop ops into plain calls and copies.
- `mir_verify.h`, `mir_verify.c`, `mir_verify_types.c`: MIR and ownership verifier. `mir_depth.c`: block-confined stack slots and depth-guard pass.
