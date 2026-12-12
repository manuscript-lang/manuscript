# src/compiler/own

Ownership and borrow checking (`own.h`). Allowed includes: see `src/layers.txt`.

Consolidated modules:
- `own.h`, `own_internal.h`: public lowering query API (`ms_own_*`), inline AST/ref predicates, and internal subpass/liveness declarations.
- `own.c`: pass entry (`ms_own_check`: `ms_own_begin`, `ms_own_module` per module, `ms_own_end`), value classification (`MsClassifier`), look/entry/borrow query APIs, and shared helpers.
- `own_cache.c`: per-module facts cache stored under the module key (`MSOW` v5), call operand overlap checks, and borrowed error relays.
- `uses.c`: use kinds from callee signatures (`uses` column) and the check that a body keeps only `move` parameters.
- `result_borrows.c`: declared result-borrow masks, mixed-return diagnostics, and escaping closures/fn-param checks.
- `borrows.c`, `borrows_internal.h`: borrow lifetime checking and its records.
- `reads.c`: reads of an owner, which conflict with a live exclusive (`var`) borrow of an overlapping place.
- `live.c`: backward liveness analysis (`ms_live_compute`, `ms_live_compute_queries`). Each `(binding, field path)` gets a number per body; a live set is an array of next uses indexed by it.
- `moves.c`: use-after-move checks and generic resource instance checks.
- `look_stores.c`: `&T` store lifetime checks, `Closeable` closer facts, and unused local diagnostics.
- `changes.c`: which places a change may reach: immutable bindings, parameters and receivers not declared `var`, and values behind a stored borrow.
