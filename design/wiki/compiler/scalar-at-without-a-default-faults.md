# `scalar_at` without a default faults

The checker filled a missing default with `-1`, and both backends passed "has a default" to the runtime, so `text.scalar_at(i)` on an offset that starts no scalar (a continuation byte, out of range) answered -1 where C faults.

- HIR keeps `HIR_NONE` for the default; lowering adds a third extra value (0 or 1, a written default) to `MOP_STR_SCALAR_AT` (now a triple op); both backends pass it as the runtime's `has_default`.
- The runtime posts the fault and returns, so each backend tests `unwinding` after the call and leaves the function at once (LLVM `sa_leave`, Cranelift `rt.leave_blk`), as a failed index does.
- Fixture: `tests/lang/faults/scalar-at-without-default-faults.mn`.
- Open: other runtime calls that post a fault inside (`"abc".slice(5, 9)`) are not followed by that test, so ms1 continues and exits 0 where C aborts 134.
