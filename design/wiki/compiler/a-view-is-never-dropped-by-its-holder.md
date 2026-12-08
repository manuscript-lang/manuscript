[Wiki](../index.md) › [Compiler](index.md)

# A view is never dropped by its holder

Verified (2026-12-03, `MS_DROPS=1`, five `tests/lang/ownership` fixtures that hung at exit): four places treated a view as an owner. Each freed a value another owner frees.

- A struct's drop glue and copy glue dropped its `&` fields. `MirStruct.field_looks` (from `field_borrows`) now skips them, as `field_is_ptr` does.
- `for x in it` binds `r := it.next()` to a compiler temporary, and `bind` refused every call for a temporary. A call that answers a borrow is a view whatever the name is, so the `bind_looking` test runs first.
- A call of an interface method that answers `&T` was a fresh value (`Builder.fresh`), so `s.items()[0]` dropped the borrowed list. It reads `ret_borrow` of the method like a plain call.
- `r := list[i].field` was an owner (`bind` only saw a bare `list[i]`). A field path over a list entry views the list.

Open: `q := xs.first() or Pair("z", "z")` binds one name to a view (entry) or an owner (default); `destructured-view-leaves-its-source-whole` still hangs. Cranelift (Debug) has no struct drop glue at all, so structs there leak instead of freeing.

Apply when: adding a way to hold or return a borrow; a hang at exit with drops on is a double free of a view.
Evidence: `tools/ms1/flow/src/flow.ms` (`bind`, `fresh`), `tools/ms1/emit/src/emit_llvm.ms` (`struct_field_unowned`).
Verify: `MS_DROPS=1 ms1 run` of `look-cursor-iterates`, `look-interface-result`, `look-stored-in-longer-lived-place`, `ref-field-nested-look`, `nested-field-assign-in-list-element` exits 0.
