# Derived equality and text are one function per type

A record that reaches itself through a list or an optional (`Tree { kids List[Tree] }`) cannot have its `==` or `to_string` written out at each use: the expansion never ends. ms1 first cut it at depth 8 and answered `true` for `==`, `"..."` for text. That gave a wrong answer with no error for a type nested deeper.

- `tools/ms1/hir/src/check_derived.ms` makes the function once per type and `kind` (`__derive_eq_<ty>`, `__derive_str_<ty>`), enters it in `method_fns` before its body is written, and every use is a call. A type that reaches itself calls the function it is part of, so no depth or size guess exists.
- The checker's per-function state is saved and replaced around the body, as for a lambda.
- Do not add a field to `Checker` for this: a `Map` field made `check_project_hir` overflow the test stack (the struct is already near that limit), so the table is `method_fns`, which already holds the runtime functions the checker makes.
- Hash has no such function: recursive types and collections are not `Hashable`, so its expansion is finite.

Fixture: `tests/lang/records/derived-operations-on-recursive-types.ms` (the previous ms1 failed it).
