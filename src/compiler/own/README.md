# src/compiler/own

Ownership and borrow checking (`own.h`). Allowed includes: see `src/layers.txt`.

Consolidated modules:
- `own.h`, `own_internal.h`: public lowering query API (`ms_own_*`) and internal pass interfaces.
- `own.c`: pass entry (`ms_own_check`), value classification (`MsClassifier`), look fields, entry reads, result-borrow queries, and shared AST/callable helpers.
- `uses.c`: use-kind inference (`uses` fact column).
- `escapes.c`: closure/method-value escape analysis and taken parameter masks/diagnostics.
- `result_borrows.c`: result-borrow mask fixpoint and mixed-return diagnostics.
- `borrows.c`: borrow/change collection.
- `live.c`: backward liveness analysis and borrow judgement/reporting.
- `moves.c`: use-after-move checks and generic resource instance checks.
- `overlaps.c`: call operand overlap checks and borrowed error relay checks.
- `look_stores.c`: `&T` store lifetime checks, immutable binding change checks, and unused local diagnostics.
- `closers.c`: `Closeable` scope-exit closer facts (`closers`).
- `own_cache.c`: incremental per-module `.msown` ownership cache.
