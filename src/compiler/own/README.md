# src/compiler/own

Ownership and borrow checking (`own.h`). Allowed includes: see `src/layers.txt`.

Consolidated modules:
- `own.h`, `own_internal.h`: public lowering query API (`ms_own_*`), inline AST/ref predicates, and internal subpass/liveness declarations.
- `own.c`: pass entry (`ms_own_check`), value classification (`MsClassifier`), look/entry/borrow/taken query APIs, and shared helpers.
- `own_cache.c`: per-module `.msmod` cache (`MSOW` v2), call operand overlap checks, and borrowed error relays.
- `uses.c`: use-kind inference (`uses` column) and `taken` parameter analysis/diagnostics.
- `result_borrows.c`: result-borrow mask fixpoint, mixed-return diagnostics, and escaping closures/fn-param checks.
- `borrows.c`: borrow lifetime checking.
- `live.c`: backward liveness analysis (`ms_live_compute`, `ms_live_compute_queries`).
- `moves.c`: use-after-move checks and generic resource instance checks.
- `look_stores.c`: `&T` store lifetime checks, immutable binding change checks, `Closeable` closer facts, and unused local diagnostics.
