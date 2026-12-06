# A trace names a closure by its enclosing function

C prints a closure frame as `<enclosing>.closure`. ms1 names a lifted body `name_closures` (`mir/display.mn`) at lowering, stores it in `MirFunc.display`, and both back ends (`emit_llvm.mn` `alloc_sp`, `cl_tables.mn`) print it; an empty `display` falls back to `display_fn_name`, which also drops `.body`, `.spec<N>` and `.M<n>_<n>`. Inlined scopes use the callee's `display`. A `__fnref_` adapter gets no function-table entry, so the frame is hidden as in C.

Still missing from traces: frames of `List.map`/`filter`, because the checker desugars them (blocked on the owned-element move error).
