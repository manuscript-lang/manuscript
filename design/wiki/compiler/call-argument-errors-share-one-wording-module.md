# Call-argument errors share one wording module

`check_call_diag.ms` holds C's wording for argument errors (missing, extra, wrong type, positional versus named). `resolve_call_args` in `check_expr.ms` calls it instead of formatting its own text, so a wording change is one edit. A return mismatch is reported at the returned expression's span, with "(in the return value)", the column C uses.

- An unknown type inside a typed binding goes through `check_type_node_unknowns`, which reports each unknown name at its own span. Reporting the head name when the whole type is `<error>` blames `Result` for an unknown `TextError` argument.
- An unknown `@std/` module gets C's "did you mean" hint from `resolve_diag.ms` (`suggest_module`), built from the bundled module list in `std_exports.ms`.
