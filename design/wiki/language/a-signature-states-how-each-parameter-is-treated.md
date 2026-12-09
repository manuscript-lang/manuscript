[Wiki](../index.md) › [Language](index.md)

# A signature states how each parameter is treated

Rule (owner, 2026-11-24): a signature states everything a caller needs; bodies are checked against signatures, never read by callers.

- A parameter borrows its argument unless the signature says `move`. A body that returns, binds, or stores a resource or generic parameter without `move` is an error (`report_taken_callable`, `src/compiler/own/uses.c`; skips `var` and function-typed parameters).
- Decision (owner, 2026-11-24, `design/proposals/argument-modes-in-signatures.md`): `hold` on an argument says the result keeps using it (frozen until the result's last use); `&T` in a type says a value references something owned elsewhere. An unmarked result is a new owned value; result `move` is gone.
- Decision (owner, 2026-11-30, superseding 2026-11-25 for closures): a plain `fn(...)` parameter borrows its callback (non-escaping); a callee that stores or returns a callback writes `move` on that parameter (`result_borrows.c:esc_report_kept_fn_params`; `Promise`-returning functions like `promise` remain scoped-held via `Tie`). `&fn` does not exist, so function-typed parameters still take no `hold` (`uses.c`). `&T` has no space.
- `SortedMap`/`SortedSet`: `SortedMap.keys`/`values` return `List[SortedItem[K]]` / `List[SortedItem[V]]` (look `type`, `src/stdlib/collections/sorted.ms:326,343`), while `SortedMap.get`/`get_or` and `SortedSet.ceiling`/`floor`/`range`/`values` borrow without requiring `Clonable`.

- Verified (2026-12-09): `own/uses.c` marks a use from the callee's signature alone; the whole-program `taken` loop and its facts column are gone. On every fixture and `tools/ms1` the loop only ever added bits for programs that then failed with "the body keeps", plus one hole: `g := f` over a plain callback `f` silently made `f` a `move` parameter. plus two holes: `g := f` over a plain callback `f`, and `other := gate` over a `var` resource, silently made the parameter a `move` one (the caller then failed with "moved here but used again"). Both now stay borrowed and the local is a second name (`tests/lang/closures/callback-parameter-local-alias.ms`, `tests/lang/ownership/var-parameter-local-alias.ms`).
- Still read from bodies: a callback a `Promise`-returning function puts in the promise it returns is held (`escape_held`, settled across modules by `ms_own_escapes`), and the callee owns it as if it were `move` (`ms_own_held_params`). A signature rule for it needs an owner decision. `escape_kept` equals `move` in a program without errors, and result borrows are `declared_mask` of the signature.

Apply when: changing parameter/result ownership, `hold`/`&T`, or stdlib signatures.
Evidence: `src/compiler/own/uses.c`, `src/compiler/own/result_borrows.c`, `design/proposals/own-soundness-and-liveness.md`, `design/proposals/argument-modes-in-signatures.md`, `design/proposals/borrowed-fields-and-looks.md`.
Verify: a body keeping a borrowed generic, resource, or function-typed parameter without `move` fails `ms check`; a `fn` parameter with `hold` or `&fn` fails `ms check`.
