[Wiki](../index.md) › [Language](index.md)

# A signature states how each parameter is treated

Rule (owner, 2026-11-24): a signature states everything a caller needs; bodies are checked against signatures, never read by callers.

- A parameter borrows its argument unless the signature says `move`. A body that returns, binds or stores a resource or generic parameter without `move` is an error (`report_taken_callable`, `src/compiler/own/uses.c`; skips `var` and function-typed parameters).
- Decision (2026-11-24, [proposal](../../proposals/argument-modes-in-signatures.md)): `hold` on an argument says the result keeps using it (frozen until the result's last use); `&T` in a type says a value references something owned elsewhere (no space). An unmarked result is a new owned value; result `move` is gone.
- Decision (2026-11-30): a plain `fn(...)` parameter borrows its callback (non-escaping); a callee that stores or returns one writes `move` (`esc_report_kept_fn_params`, `result_borrows.c`). `&fn` does not exist, so function-typed parameters take no `hold`.
- Verified (2026-12-09): `uses.c` marks a use from the callee signature alone (no whole-program `taken` loop). The loop had made `g := f` over a callback and `other := gate` over a `var` resource silently `move` parameters; both now stay borrowed (`tests/lang/closures/callback-parameter-local-alias.ms`, `tests/lang/ownership/var-parameter-local-alias.ms`).
- Decision (2026-12-09): a promise is treated like a closure. `promise(move entry)` owns its callback; a call result that is a resource holds the callbacks moved into the call (`esc_holds`): captures stay borrowed while the result is in scope and move with it when it is returned, stored or moved. No type or function name is read. A wrapper putting its callback into a returned promise writes `move` (`tests/diagnostics/ownership/callback-into-returned-promise-needs-move.ms`).
- `SortedMap.keys`/`values` return `List[SortedItem[K]]`/`[V]`; `SortedMap.get`/`get_or` and `SortedSet.ceiling`/`floor`/`range`/`values` borrow without needing `Clonable` (`src/stdlib/collections/sorted.ms`).

Evidence: `src/compiler/own/uses.c`, `own/result_borrows.c`, [own-soundness](../../proposals/own-soundness-and-liveness.md), [borrowed-fields](../../proposals/borrowed-fields-and-looks.md).
Verify: a body keeping a borrowed generic, resource or function-typed parameter without `move` fails `ms check`; a `fn` parameter with `hold` or `&fn` fails.
