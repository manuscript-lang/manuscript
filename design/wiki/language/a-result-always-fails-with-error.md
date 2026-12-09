[Wiki](../index.md) › [Language](index.md)

# `T!` always fails with `Error`

Decision (Chinmay, 2026-12-09): "get rid of custom errors and only allow error to be passed up." A result is `T!`, and its failure is always the prelude `Error`.

- `Result[T]` has one type parameter: `ok(value T)` and `error(cause Error)`. Users never write `Result[...]` in a type (rejected like `Nullable[T]`); `T!Error` parses and `ms fmt` writes `T!`; `Int!String` is rejected with "a result's failure is always Error".
- `?` on a result needs only an enclosing function that returns a result. There is no error type to compare and nothing to convert.
- Why: `Error` has no type parameters and no `&` fields, so a failure never borrows from anything. `f(x)?` on a `&T!` is decided by the signature alone; a generic `E` could have held a borrow. Keep `Error` that way: do not add a type parameter or a borrowed field to it.
- Telling failures apart: `kind`. A module that mints its own kind exports it as a constant (`export CIRCUIT_OPEN := "ECIRCUITOPEN"` in `resilience.ms`). Extra context goes in `details`; `Error` gets no payload field.
- When every outcome is expected and callers must handle each, it is not a failure: return a plain enum (`decode_first` returns `Utf8Decode { Scalar(value) InvalidData Incomplete }`).
- Cost accepted: no exhaustive `match` over failure cases, and every result is a move type (`Error` owns a map), so `.map`, `.and_then`, `.map_error` and `.or_else` take the result and a reused one needs `.clone()`.
- `ok(1)` alone now has a full type (`Int!`); `error(Error("x"))` alone still needs a success type.

Apply when: writing a fallible API, an error example, or a diagnostic that names a result. Do not reintroduce a second type parameter, a per-module error type, or a wrapper such as `CircuitError[E]`.
Evidence: [core.ms](../../../src/stdlib/core/core.ms), [parse_type.c](../../../src/compiler/syntax/parse_type.c), [results guide](../../../documentation/core-language/errors/results.md), [suffix fixtures](../../../tests/diagnostics/accepted/result-suffix-forms.ms).
Verify: `tests/diagnostics/syntax/result-failure-is-always-error.ms` and `result-has-no-long-spelling.ms` are rejected; `tests/lang/stdlib/resilience.ms` branches on `CIRCUIT_OPEN`.

Verified (2026-12-09): type arguments in an expression (`id[Int!String](..)`, `List[Result[Int, Error]]()`) are read a second time as written types once the bracket is known to hold types (`parse_bracket`), so every type rule applies there too; guarding a type rule with `speculative == 0` alone used to skip it in expressions. A type that heads a case (`Result[Int, Error].ok(1)`, `Slot[Int, String].Full(1)`) reports extra type arguments (`body_resolve_head_args`); before, it reached lowering and crashed.

Decision (design review, 2026-12-09): `Result` never appears in source. The qualified head is rejected in a call, a bare case and a `match` arm ("Result has no qualified cases", keyed on the builtin, as for a nullable); write `ok(value)` / `error(cause)`, and put the type on the binding when nothing else gives it (`r Int! := error(cause)`). Do not add `error[Int](..)`. General rules that came with it, none keyed on `Result`: an `==` or `!=` operand that is a case of a generic alternative takes its peer's type, as a list literal already did, and beside a `T?` it takes `T` (`takes_peer_type`, `peer_type`, `exprs_ops.c`); `==` operands of two different types are an error instead of a lowering crash (`operands_differ`); a binding, a pair of `==` operands, or a closure result whose type still has an open type parameter is reported at the check (`stmt_bind`, `result_pending` in `call_report.c`, rechecked at the closure end in `lambda_expr`) where before it passed `ms check` and crashed lowering; a bare payload-less case fills a `T?` context (`case_context`, `exprs.c`). An enum case named `ok`, `error` or `null` is rejected at its declaration, extending the prelude-name rule, because the result side can no longer be qualified. A local named like a case gets "the local `error` hides the case error(...)".
