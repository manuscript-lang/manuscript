[Wiki](../index.md) › [Language](index.md)

# A signature states how each parameter is treated

Rule (owner, 2026-11-24): a signature states everything a caller needs; bodies are checked against signatures, never read by callers.

- A parameter borrows its argument unless the signature says `move`. A body that returns, binds, or stores a resource or generic parameter without `move` is an error (`ms_own_taken_report`, `src/compiler/own/taken.c`; skips `var` and function-typed parameters).
- Decision (owner, 2026-11-24, `design/proposals/argument-modes-in-signatures.md`): `hold` on an argument says the result keeps using it (frozen until the result's last use); `&T` in a type says a value references something owned elsewhere. An unmarked result is a new owned value; result `move` is gone.
- Decision (owner, 2026-11-30, superseding 2026-11-25 for closures): a plain `fn(...)` parameter borrows its callback (non-escaping); a callee that stores or returns a callback writes `move` on that parameter (`escapes.c:report_kept_fn_params`; `Promise`-returning functions like `promise` remain scoped-held via `Tie`). `&fn` does not exist, so function-typed parameters still take no `hold` (`taken.c:report_function_modes`). `&T` has no space.
- `SortedMap`/`SortedSet`: `SortedMap.keys`/`values` return `List[SortedItem[K]]` / `List[SortedItem[V]]` (look `type`, `src/stdlib/collections/sorted.ms:326,343`), while `SortedMap.get`/`get_or` and `SortedSet.ceiling`/`floor`/`range`/`values` borrow without requiring `Clonable`.

Apply when: changing parameter/result ownership, `hold`/`&T`, or stdlib signatures.
Evidence: `src/compiler/own/taken.c`, `src/compiler/own/escapes.c`, `src/compiler/own/result_borrows.c`, `design/proposals/own-soundness-and-liveness.md`, `design/proposals/argument-modes-in-signatures.md`, `design/proposals/borrowed-fields-and-looks.md`.
Verify: a body keeping a borrowed generic, resource, or function-typed parameter without `move` fails `ms check`; a `fn` parameter with `hold` or `&fn` fails `ms check`.
