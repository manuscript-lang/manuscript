# A dying string grows in place

`s = s + piece` and `s += piece` copied all of `s` every time: 300k appends took 41 s (`report` 21 s and out of memory, `exprparse` over 100 s). C's `strfuse` lets the concat take `s` when the old value is dropped right after. ms1 now does the same in `tools/ms1/opt/src/strgrow.ms`:

- A `str.concat` or `str.join` whose first operand is the only use of a `local.load` of `s`, followed in the same block by the unconditional `drop s` with nothing between that names `s`, becomes `MOP_STR_APPEND` (`msrt_string_append`) or `MOP_STR_JOIN_GROW` (`msrt_string_extend`, the parts, `msrt_string_close`); the drop is removed. The runtime grows an owned block with spare room (logarithmic reallocations) and joins when the string is inline, a view or a literal.
- The load may be in an earlier block than the join (an f-string with calls splits blocks): no block that lies on a path between them, nor the parts of the two end blocks, may name `s`.
- A pointer-backed local qualifies only when it is a `var` parameter (the caller's string, unreachable meanwhile).
- `grow_module_strings` runs the pass in Debug builds too (no optimizer there): `concat` becomes `append`; joins only exist after the optimizer's fusion.
- The pass needs the drop: ms1 drops are still behind `MS_DROPS=1`, and without them every overwritten string leaks (the fixture cannot finish). Enabling drops by default belongs to the lead thread.

Fixture: `tests/lang/strings/appending-to-a-string-grows-it-in-place.ms` (same output as C on Release and Debug with `MS_DROPS=1`).
