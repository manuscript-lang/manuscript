[Wiki](../index.md) › [Standard-library design](index.md)

# Collections move to Manuscript over raw slots, one plain MIR op each

Decision (owner, 2026-12-09): `List`, then `String`, `Map` and `Option`, become stdlib Manuscript over `Ptr[T]`; raw memory is allowed inside stdlib internals and a file that allows `ffi` hides it. The language has no `Vec`: the stand-in is `StdList` in `@std/internal/list.ms` until it becomes `List`. `x[k]` goes through interfaces met by method shape; in-place slot changes go through a `slot` operation returning `Ptr[V]`, not by making every `&T` result an address (computed views such as `msrt_map_keys` are returned by value, and function types carry the convention).

- `@std/internal/raw.ms` is the whole trusted base: each primitive lowers to one existing MIR op (`fn_raw_function`, `src/compiler/lower/lower_c.c`). Add a primitive only when no composition of these works.
- Keep the built-in's growth (4, then double) and faults, or allocation counts and fault text diverge.
- Verified: without addresses as LLVM `ptr` (PR 8681) the record's fields are reloaded every iteration (155.5M against 117.5M instructions); Debug is 5.7x slower until a MIR inliner exists.
- A bundled record that owns raw memory declares `fn move drop() Void`; drop glue hands the value to it (owner, 2026-12-09: `drop` moves its receiver, so the value is unusable after), inside that body `self` is changed in place and not dropped again, its own `clone()` replaces the field-by-field clone, and its fields must need no release. A program's `drop` method is an ordinary method.
- Verified failure: `raw_put` lowered to a borrowing `store`, so the caller still dropped the value and the list read freed Strings. It is a `put` when the element needs a drop; a fixture for a raw primitive must use an element that owns memory and read it back after later allocations.
- Verified: a written type argument is the instance. `raw_take[T](slot)` in a `T?` result used to instantiate at `T?` and read the wrong slot shape.

Apply when: writing a collection in the stdlib, adding a raw primitive, or deleting a `list.*` MIR op.
Evidence: [proposal](../../proposals/list-in-stdlib.md), [fixture](../../../tests/lang/lists/std-list-raw.ms), [type argument fixture](../../../tests/lang/generics/explicit-type-argument-wins.ms).
Verify: `ms build --emit mir --opt` of a `StdList[Int]` loop shows `ptr.add`, `load`, `store` and no `list.*` op.
