[Wiki](../index.md) › [Compiler and build](index.md)

# Moves and closes work on the owner's storage, never a copy

Decision (Chinmay, 2026-11-02): runtime objects have one owner and no reference count, so moves take the value out of its local (`src/compiler/own/moves.c`, `src/compiler/lower/lower_func.c`) and closes run on the owner's storage (`src/compiler/lower/lower_close.c`).

- **Moves:** Bindings moved on all paths (`must_move`) move as SSA values without a scope drop; conditionally moved bindings keep an optional/held state (`Local.opt` or slot `held` flag) so only surviving paths drop or close. Destructuring (`lower_destructure.c`) moves resource parts into pattern bindings and closes unnamed omitted fields (`_`).
- **Partial field moves:** A `type` that moved a field out tracks moved fields per branch in a runtime bit mask and closes remaining resource fields in reverse declaration order (`settle_moved_vars` in `lower_scope.c`; fields declared after the scope's last closing owner settle before `scope.end`). Reassigning a moved cell checks `x = f(x)` (`fn_cell_gives_up`) vs `fn_closing_assign` so an already-moved value is not double-freed.
- **Dynamic calls & captures:** Function values and any type holding a function are not `Clonable` (`holds_function` in `implements.c`). Calls through function values and interfaces pass `move` arguments by ownership (`design/proposals/owned-arguments-through-dynamic-calls.md`). Escaping closures/promises own captured closable resources even when `mir_needs_drop` is false (e.g., `Pipe`).
- **Close & fault safety:** A `Closeable` `move fn close() Void!` is idempotent across explicit close and scope exit; `List.set` and slot closes keep container/scratch storage valid across panics so guarded-task unwinds never double-close.

Apply when: adding a lowering path that reads a moved local, closes a value, or emits `copy`/`clone` on an object or function type.
Evidence: `src/compiler/own/moves.c`, `src/compiler/lower/lower_close.c`, `src/compiler/lower/lower_destructure.c`, [close-in-place fixture](../../../tests/lang/stdlib/close-in-place.ms), [resource_field_move fixture](../../../tests/checks/ownership-counts/resource_field_move.ms).
Verify: `make leak-check`, `make count-check`, `make copy-check`, `make close-matrix`.
