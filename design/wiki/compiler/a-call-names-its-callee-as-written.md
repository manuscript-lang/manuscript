# A call names its callee as written

`written_callee` (`check_expr.mn`) spells a callee as C's `append_callee_name` does: `f`, `values.map`, `m.add`; any other expression gives an empty name. The text appears in `missing argument ... in call to m.add` and in `(in argument 'transform' of values.map)`, not the bare method name.

The "cannot change" diagnostics (`report_immutable_change`) are marked `late`: C runs its ownership pass only on a program with no other error, so `check_project` drops them when anything else is reported. Ownership diagnostics ported later should set the same flag.
