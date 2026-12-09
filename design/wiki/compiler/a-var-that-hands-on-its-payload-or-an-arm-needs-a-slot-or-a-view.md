[Wiki](../index.md) › [Compiler and build](index.md)

# A `var` that hands on its payload needs a slot; an `if` over borrowed parameters views

Verified (2026-12): `var g = res.get()` over a `var res` Result at its last read took the payload with `alt.take` while the `var` kept its SSA value, so the scope dropped it again ("drop used after it was consumed" in Debug, a silent double drop in Release). `own/look_stores.c` now flags the receiver of `r.get()` at its last read as moved, so a `var` gets the slot that a move leaves empty. Reading it as the use of the call (`MS_USE_MOVE`) broke promise tests: do not.

`x := if c { a } else { b }` over parameters the function only borrows is a view of the arm it picks (`own/uses.c`, `arms_view_borrowed_params`); it used to move them and report "copied implicitly". Mixed arms (one owned, one borrowed) still move, so the borrowed one needs `.clone()`.

Open: `inner := h.inner` of a resource field, then `inner.close()` consumes a view and the record closes the field again (double close). Moving at the bind would change what the record keeps, so it is the owner's decision.
Apply when: lowering or checking a move out of a `var`, or a name bound to an `if` or `match`.
Verify: `tests/checks/ownership-counts/var_result_get_takes_payload.ms`, `if_binds_borrowed_params.ms`.
