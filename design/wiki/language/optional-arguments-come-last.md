[Wiki](../index.md) › [Language](index.md)

# Optional arguments come last

Decision (Chinmay, 2026-11-15, 2026-11-16): a parameter or constructor field with a default, or of type `T?` (which defaults to `null`), may not precede a required one (`HttpResponse(status, body, headers)` is the model). Note: `src/compiler/check/bodies.c:489-524` currently checks `T?` last on `type` fields and exempts `T?` without a written `= ...` on `fn` params (`ok_or`); Stage 3 of `design/proposals/wiki-agents-language-cleanup.md` aligns `fn` params with an explicit `ok_or` exception.

Apply when: adding a function, method, or `type` to the stdlib or examples.
Evidence: `src/compiler/check/bodies.c:489-524`, `tests/lang/functions/positional-arguments.ms`, `tests/diagnostics/`.
Verify: a required `type` field following a `T?` or defaulted field is rejected by `ms check`.
