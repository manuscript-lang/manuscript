[Wiki](../index.md) › [Language](index.md)

# `T!` and `T?` are type suffixes; there is no `some`

Decision (Chinmay): `T!` is a result, a `T` or an `Error`, mirroring `T?` for optionals. It is the only result spelling (`Result[...]` in a type is rejected, like `Nullable[T]`), and only `Error` may follow the bang ([`T!` always fails with `Error`](a-result-always-fails-with-error.md)). `T?` is the only optional spelling (`Nullable[T]` is rejected): a plain `T` converts where `T?` is expected, `some(...)` and `none` are rejected (use `null`), `T?` fields default to `null`, and `a?.b` is `(a?).b`.

Apply when: writing signatures, examples, stdlib code, or changing type-suffix parsing. 
Evidence: [results](../../../documentation/core-language/errors/results.md), [optionals](../../../documentation/core-language/types/optionals.md), [result-shorthand](../../proposals/result-shorthand.md), [nullable-types](../../proposals/nullable-types.md).
Verify: `Int!Error` formats to `Int!`; `Result[Int]`, `Int!String`, `some(1)`, `none`, and `Nullable[Int]` are rejected.

Decision (Chinmay, 2026-12): the name `Optional` is gone. The stdlib enum that backs `T?` is `Nullable` (a reserved prelude name users cannot write as `Nullable[T]`); `Optional.some(x)` and `Optional.null` arm forms were removed. Messages say "nullable".
A qualified arm over `T?` (`Optional.some(n)`) reports "a nullable has no qualified cases" in both checkers.
