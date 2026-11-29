[Wiki](../index.md) › [Language](index.md)

# Interface conversion rules

Implicit interface conversion, no construction syntax, and borrowed values becoming views.

## Implementing types convert to their interface implicitly

Decision (Chinmay): a `type` whose own methods satisfy `I` passes wherever `I` is expected (no `impl` keyword). A read-only argument borrows the operand; a stored position moves it at its last use (or clones when borrowed). Construction syntax (`Shape(x)`) is rejected.

## Interface conversions of borrowed values are views

Decision (Chinmay, 2026-11-01, `design/proposals/views.md`): converting a borrowed value to an interface (`return cause` as `Reportable`, `e Reportable := cause`, a widened borrow-returning call, `?` of one) builds a view rather than copying. The vtable word's low bits say what the interface value owns (`0` box and payload, `1` box only, `2` nothing).

- An interface with a `var fn` operation (`ReadStream`, `WriteStream`) keeps copying a borrowed operand (`contract_mutates`), preventing mutation through a borrowed view.
- An interface value has no `.clone()` (`Reportable` offers only its declared operations); ownership diagnostics advise using the value in place or converting a `.clone()` of the concrete value.

## A `type`'s own methods satisfy an interface by shape

Decision (Chinmay, 2026-11-10): a `type` has one method per name (`fn Type.name`, `fn var Type.name`). `src/compiler/check/implements.c` matches own methods by signature and type parameters by position (`Method::closes` makes an own `fn move close() Void!` `Closeable`; `equals`, `hash`, `compare`, and `to_json` satisfy `Equal`, `Hashable`, `Comparable`, and `JsonEncode`).

- Contract defaults are not inherited; restate defaults on the own method (`options RunOptions = RunOptions()`).
- Any own `fn move close() Void!` makes a `type` `Closeable` (called at scope end), so stream drivers closed through `ReadStream`/`WriteStream` must keep `close` idempotent.

Apply when: changing interface views, generic matching, `src/compiler/check/implements.c`, or conversion diagnostics.
Evidence: `tests/lang/interfaces/interface-views.ms`, `tests/lang/stdlib/shape-interfaces.ms`, `tests/lang/reject/shape-interface-mismatch.ms`, [receiver-methods](../../proposals/receiver-methods.md).
Verify: `make conform` (`interface-views.ms`, `shape-interfaces.ms`, `stream-close-once.ms`).
