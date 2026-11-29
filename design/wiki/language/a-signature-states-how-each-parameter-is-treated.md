[Wiki](../index.md) › [Language](index.md)

# A signature states how each parameter is treated

Rule (owner, 2026-11-24): a signature states everything a caller needs; bodies are checked against signatures, never read by callers.

- A parameter borrows its argument unless the signature says `move`. A body that returns, binds, or stores a resource or generic parameter without `move` is an error (`ms_own_taken_report`, `src/compiler/own/taken.c`; skips `var` and function-typed parameters).
- Decision (owner, 2026-11-24, `design/proposals/argument-modes-in-signatures.md`): `hold` on an argument says the result keeps using it (frozen until the result's last use); `&T` in a type says a value references something owned elsewhere. An unmarked result is a new owned value; result `move` is gone.
- Decision (owner, 2026-11-25): a function is not an owned value. A function-typed parameter takes no `move` or `hold`, and `&fn` does not exist; closure ownership (`escapes.c`) comes from what the callee does with the function. `&T` has no space.
- `SortedMap`/`SortedSet`: `SortedMap.keys`/`values` return `List[SortedItem[K]]` / `List[SortedItem[V]]` (look `type`, `src/stdlib/collections/sorted.ms:326,343`), while `SortedMap.get`/`get_or` and `SortedSet.ceiling`/`floor`/`range`/`values` borrow without requiring `Clonable`.

Apply when: changing parameter/result ownership, `hold`/`&T`, or stdlib signatures.
Evidence: `src/compiler/own/taken.c`, `src/compiler/own/result_borrows.c`, `design/proposals/argument-modes-in-signatures.md`, `design/proposals/borrowed-fields-and-looks.md`.
Verify: a body keeping a borrowed generic or resource parameter without `move` fails `ms check`; a `fn` parameter with `move`/`hold`/`&` fails `ms check`.
