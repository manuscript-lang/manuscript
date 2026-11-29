[Wiki](../index.md) › [Testing and conformance](index.md)

# The close matrix generates every resource shape and construct

Verified (2026-11-09): the resource matrix covers standard operations, but the same "close once" duty is also implemented per language construct in `src/compiler/lower` (`lower_close.c`, `lower_call.c`, `lower_match.c`, `lower_closure.c`), so a construct nobody wrote a fixture for can still leak or double close. `make close-matrix` (`tools/close-matrix.ms`, run in `nightly-safety.yml` on `main`) generates each (shape × construct): shapes are a bare resource, `Optional`, `List`, `Map`, a `type`, an `enum`, a `Result`, and a `List` of `Optional`; constructs are scope end, early return, `?` error, loop exits, reassignment, by-value arguments (direct, method, method value, function value, interface, generic, later `?`), returned owners, closures that borrow or escape, promise capture, result and cancellation, explicit close, `if v := x`, `match`, and destructuring. The oracle is the resource matrix's: exit normally, and every `made-N` is matched by exactly one `closed-N`.

First run (792 runs, Debug and Release) found two leaks, both in staging an argument that changes type on the way into a call:

- A temporary converted to an `Optional` parameter (`take(Door("x"), fails()?)`) was held as the optional lowering built, and `part_closer_mir` found no closer, so a later argument's `?` error leaked it.
- A temporary passed to a `Closeable` interface parameter (`look(Door("x"))`) became an owned interface value that was dropped without its close.

Root cause: `source_tys` (MIR type to checker type, read by every closer lookup) is filled when a checker type is lowered. The optional built for an argument conversion exists before the callee's `T?` parameter is lowered, so its entry is missing (order-dependent), and interface types are never entered. A missing entry reads as "not a resource" and nothing closes. `part_closer_mir` now takes the closer from the MIR kind when there is no entry: an interface from its vtable entry, an optional from its payload's closer (`generated_closer`). A record, alternative, list or object type with no entry is a debug assertion, so a lowering-made type that holds resources fails loudly instead of leaking. Never decide "not a resource" from a missing `source_tys` entry.

Decision (2026-11-19, Chinmay): `close` is `move fn close() Void!` (`fn move` on concrete types) and an ordinary move method, with no close-only calling-convention exception: closers take the value (`fn(move T)`) in scope-end, unwind, and part-closing helpers. `move` means taking ownership everywhere: a plain or `var` parameter that the body closes or passes to a move position is an error (`tests/lang/reject/closing-a-plain-parameter-needs-move.ms`). A half close is a partial move of a resource field out of a mutable holder with a refill in the next statement, and `ReadStream.end()`/`WriteStream.end()` are the stdlib form. See `design/proposals/close-is-an-ordinary-move.md`.

Apply when: adding a construct that moves, drops or closes a value, or a lowering step that changes a value's MIR type before a call.
Evidence: [tools/close-matrix.ms](../../../tools/close-matrix.ms), fixtures `close-optional-parameter-later-try.ms` and `close-interface-parameter-temporary.ms` under `tests/lang/stdlib/`.
Verify: `make close-matrix` ends with `0 failing`; a new construct is a row in `constructs()`.
