[Wiki](../index.md) › [Compiler and build](index.md)

# A `&T` result is an address, read from the signature alone

Decision (owner, 2026-12-10: "`&T` is supposed to be a reference", "don't derive anything from body"): a function with a body and a written `&T` or `&T?` result is lowered once, takes every parameter it does not consume by address and returns a `ptr` (`ms_own_place_result`, `src/compiler/own/places.c`). Text, bytes and interface results, bodiless declarations and `&T!` stay values. The rule never looks at the body: a body that cannot give an address is a checker error (`report_carried`, `own/result_borrows.c`), not a second convention.

- **Readers:** a call that only reads goes through `@f.read`, a generated adapter with the by-value signature (`lower_reader`). It keeps interface tables, function values and the take-from-a-temporary paths as they were. A second, address-returning copy of each function was built first and rejected ("looked like a second copy"); loading at each call site broke `fn_take_from_temporary`.
- **No copy in the reader:** it passes `ptr.of %param`, the pointer a wide parameter already arrives behind. A `slot` plus `store` there made a loop of `&T` reads 1.5 times slower (535 ms against 343 ms).
- **Debug copies the reader in:** Cranelift inlines nothing, so `opt_leafinline` copies a small compiler-made adapter (no source file) into its callers whatever it calls, after copying leaves into it; `load (ptr.of v)` then folds to `v` (`opt_simplify_fold.c`). Left as a call, a loop of `&T` reads ran 2.6 s against 1.42 s on main; copied in, 1.92 s, and the Debug benchmark suite matches main. Adapters that call each other are not copied (the first try never ended).
- **An address is a use:** `opt_lastuse` follows `ptr.of`, `ptr.field`, `ptr.alt` and a call that returns `ptr` when it looks for a value's last use. Without it the drop of a `Result` moved in front of the loop that read through `get()`, and the first entry printed as zero bytes (`tests/lang/ownership/address-result-read-in-a-loop-keeps-its-owner.ms`). The Cranelift cell of such a value is not pooled either.
- **Every unconsumed parameter goes by address**, not only `hold` ones: the `hold` check gives up on some bodies (issue 8761), and those still need an address to return.
- **Cells stay live:** a frame cell whose address goes to a function returning `ptr` is `ACCESS_ESCAPE` (`mir_depth.c`). Without it the LLVM back end reused the cell for the loaded part and a Release build read garbage (`dl_Release`).
- **Faults:** the caller checks `msrt_unwinding` after an address call before it loads; a faulting callee returns an undefined address.
- **`var` propagates:** `var x = f(a)` changed in place names the part, so the owner must be `var` (`ms_own_held_changes`, which runs after the moves pass because a receiver at its last use gives its payload away instead).
- **Layout:** a nested value has one offset and its own layout inside its parent (`MirShape.offsets`), so `ptr.field` and `ptr.alt` are plain additions. Regrouping a case's leaves by kind is what made a case field unaddressable.
- **Left:** a `&T` in a field or list element, and one from a function value or interface operation, are still values; the checker has no `&T` type (`List[&K]` is `List[K]` to it).

Apply when: touching borrow results, `hold` lowering, alternative layout, or frame cell reuse. Proposal: [address-results.md](../../proposals/address-results.md).
