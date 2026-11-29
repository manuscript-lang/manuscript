[Wiki](../index.md) › [Language](index.md)

# `?` unwraps Results and Optionals; there is no `?.`

Decision (Chinmay, 2026-11-18): postfix `?` means "the value, or leave the function" for both `Result` and `Optional`, and `a?.b` is `(a?).b`. An absent `Optional` returns `null` from an Optional function or returns from a `Void` function (lexical: nearest enclosing function or closure); a function cannot mix `Result` and `Optional` `?` returns. `?` inherits access from its operand place.

Failure mechanism: in-place mutation lowering (`var` receiver/argument, place updates) must treat `MS_U_TRY` of an Optional place as that place (`optional_try`), and the ownership walker's `is_place` / `borrowed_call_root` must match.

Apply when: designing or changing `?`, Optional/Result unwrapping, or in-place changes through an Optional.
Evidence: [proposal](../../proposals/question-mark-unwraps-optionals.md), [propagation](../../../documentation/core-language/errors/propagation.md).
Verify: `f()?.name` works on both `Result` and `Optional`; mutating through `(immutable_opt?)` is rejected.
