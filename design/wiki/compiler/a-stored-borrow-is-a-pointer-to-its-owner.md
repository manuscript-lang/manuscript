[Wiki](../index.md) › [Compiler and build](index.md)

# A stored borrow is a pointer to its owner

Decision (owner, 2026-12-10): `&T` inside a type (`List[&T]`, a field) is the checker type `Ref[T]` and a real pointer. `List[&T]` is not `List[T]`, nothing converts between them, and `.clone()` is the deep copy to `List[T]`. A function value cannot return or keep a borrow; an interface operation can return one.

- **Checker:** a borrow type is a storage type. An expression that reads one gets `T` and `MS_CONV_DEREF`; a `T` stored where `&T` is expected gets `MS_CONV_REF` (`check/exprs.c`, `check/diagnose.c`). No expression has type `&T`; `&T?` is read through in `or` (`lower_opt_view_through`). A borrow of text, bytes or an interface is the value itself (`ms_ty_ref_is_itself`), so `List[&String]` is `List[String]`.
- **Ownership:** any type that holds a `Ref` is a look type (`ms_check_look_record`). A holder borrows from the statement that stores the borrow (`tie_stored` in `own/borrows.c`; `ms_own_loop_holds` covers the next turn of a loop). A change through a stored borrow needs a `var` owner in the same function and conflicts with every other borrow of it. Never accept a stored borrow the pass cannot place: a call through a function value that stores one is an error (`own/look_stores.c`).
- **Lowering:** a name stored as a borrow must have one address for its whole life. The prescan marks it (`LF_BORROW_STORED`, `lower_func.c`) so loop items, match payloads and `x := place` bind by address and an immutable owner lives in a cell. A value with no address is an internal error (`stored_borrow`), never a silent copy. A function whose result or `var` parameter type holds a `Ref` takes its `hold` parameters by address on both sides (`lower_held_by_address`).
- **Stdlib:** `Map.keys`/`values` are written in `collections/map.ms` over the bounds-checked `Table.slot_count`/`is_live`/`slot_view` operations. Methods for lists of borrows use the receiver form `fn List[&T Bound].m()`. A `// ms: allow_effect ffi` header needs a blank line after it, and a stdlib module is capped at 600 lines of code (MSL137): move helpers to `internal/` instead of trimming behavior.

Apply when: touching `Ref`, look types, `keys`/`values`, or any rule that stores, returns or changes through a borrow.
Evidence: [proposal](../../proposals/stored-borrows-are-pointers.md), fixtures `tests/lang/ownership/stored-borrows-*.ms`, `tests/diagnostics/ownership/stored-borrow-*.ms`.
Verify: `ms build --emit mir` shows `ref<T>` elements and no `clone` for `m.values()`; the fixtures run clean under valgrind.
