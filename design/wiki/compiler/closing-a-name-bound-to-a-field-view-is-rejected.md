[Wiki](../index.md) › [Compiler](index.md)

# Closing a name bound to a field view is rejected

Verified (2026-12-07): `inner := h.inner` binds a view of a field, and `h` keeps owning it. `inner.close()?` loaded the field bits and the record slot closed them again, so `inner 1` printed twice. A view is immutable, so it cannot be moved; the owner is.

- `check_move_receiver` (`own/moves.c`) now reports a `move` receiver that is a name in `pass->borrowed` and holds a resource, as it already does for a plain parameter.
- `h.inner.close()?` (a path, not a name) and `j := i; j.close()` (name to name, `i` the owner) are unchanged.

Apply when: adding a way to bind a view; any consuming use of a view name needs the same check.
Evidence: `tests/diagnostics/types/closing-a-field-view-is-rejected.ms`.
