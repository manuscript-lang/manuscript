[Wiki](../index.md) › [Language](index.md)

# `T!` always fails with `Error`

Decision (Chinmay, 2026-12-09): "get rid of custom errors and only allow error to be passed up." A result is `T!`; its failure is always the prelude `Error`.

- `Result[T]` has one parameter (`ok(value T)`, `error(cause Error)`) and is never written in a type; `T!Error` formats to `T!`; `Int!String` is rejected ("a result's failure is always Error"). `?` needs only an enclosing result-returning function.
- Why: `Error` has no type parameters or `&` fields, so a failure never borrows and `f(x)?` on a `&T!` is decided by the signature alone. Never add a type parameter or borrowed field to `Error`.
- Tell failures apart by `kind`; a module's own kind is an exported constant (`CIRCUIT_OPEN` in `resilience.ms`); context goes in `details`. When every outcome is expected, return a plain enum (`Utf8Decode`), not a failure.
- Accepted cost: no exhaustive `match` over failures; results are move types (`Error` owns a map), so `.map`/`.and_then`/`.map_error`/`.or_else` take the result and reuse needs `.clone()`.
- Decision (design review, 2026-12-09): `Result` never appears in source. A qualified head in a call, bare case or arm reports "Result has no qualified cases"; write `ok(v)`/`error(c)` and annotate the binding (`r Int! := error(cause)`); no `error[Int](..)`. An enum case named `ok`, `error` or `null` is rejected at its declaration; a local named like a case reports "the local `error` hides the case".
- Verified: type arguments in an expression are re-read as written types once the bracket is known to hold types (`parse_bracket`), so guarding a type rule with `speculative == 0` alone skipped it there. General rules that came with it (none keyed on `Result`): an `==` operand that is a case of a generic enum takes its peer's type (`takes_peer_type`, `exprs_ops.c`); `==` on different types is an error (`operands_differ`); a binding, `==` pair or closure result with an open type parameter is reported at check (`stmt_bind`, `result_pending`, `lambda_expr`) instead of crashing lowering; a payload-less case fills a `T?` context (`case_context`).

Evidence: [core.ms](../../../src/stdlib/core/core.ms), [parse_type.c](../../../src/compiler/syntax/parse_type.c), [results guide](../../../documentation/core-language/errors/results.md).
Verify: `tests/diagnostics/syntax/result-failure-is-always-error.ms` and `result-has-no-long-spelling.ms` are rejected; `tests/lang/stdlib/resilience.ms` branches on `CIRCUIT_OPEN`.
