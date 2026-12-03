[Wiki](../index.md) › [Compiler and build](index.md)

# A failed native becomes an `Error` in MIR, through core's one builder

Verified (2026-12-03): the self-hosted compiler follows C. An `extern fn` that returns `T!` is called as `Result[T, NativeFailure]` (a status and the native's text); MIR lowering (`lower_status_call`) turns the failure into the `Error` with `msstd_status_error` from `core.ms`, passing the native's `@domain` and the declaring file's `// ms: words` lines. Both back ends only build the raw result, so the status table, kinds and words live in one place (`core.ms`).

- Do not build an `Error` inside a back end: the old `.ms_status_to_error` helper and the Cranelift kind table dropped the message.
- The checker gives each such extern its `raw_ret_type` and reaches the builder (`Checker.note_status_call`); a call path that skips it leaves the zero `Error`.
- A block with a type answers its last expression, whatever the node (`lower_branch_val`); a nested `if` once lost the value of an `&&` chain, so `Result ==` was false.
- `Map ==` compares by contents in HIR (`emit_equal`). `Set ==` still compares by identity.

Apply when: changing native calls, `Error` construction, or `==` on maps and results.
Evidence: `tests/lang/records/error-value-equality.ms`, `tests/lang/stdlib/numbers.ms`.
