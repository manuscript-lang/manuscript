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
- `mir_print.c`: the text form (`ms build --emit mir`), a dump only; passes exchange the in-memory module.
- `mir_persist.c`: dense ID sets/maps and arena-backed `uint64_t` hash maps for ownership passes.
- `mir_glue.h`: the table of generated glue functions a module carries (types and lookup only; `mirpass` makes them).
- `mir_callgraph.c`: call graph and the functions that must keep a depth check. `mir_cells.c`: which stack slots and held cells are live together (the emitters share storage by it).
- Single job: the IR itself (types, module, builder, layout, analyses, verifier, text form). Passes that rewrite it live in `compiler/mirpass`; static data, symbols and CGUs built from it in `compiler/mirdata`.
