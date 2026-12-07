[Wiki](../index.md) › [Language](index.md)

# `?` unwraps Results and Nullables; there is no `?.`

Decision (Chinmay, 2026-11-18): postfix `?` means "the value, or leave the function" for both `Result` and `nullable`, and `a?.b` is `(a?).b`. An absent `nullable` returns `null` from a nullable function or returns from a `Void` function (lexical: nearest enclosing function or closure); a function cannot mix `Result` and `nullable` `?` returns. `?` inherits access from its operand place.

Failure mechanism: in-place mutation lowering (`var` receiver/argument, place updates) must treat `MS_U_TRY` of a nullable place as that place (`optional_try`), and the ownership walker's `is_place` / `borrowed_call_root` must match.

Apply when: designing or changing `?`, nullable/Result unwrapping, or in-place changes through a nullable.
Evidence: [proposal](../../proposals/question-mark-unwraps-optionals.md), [propagation](../../../documentation/core-language/errors/propagation.md).
Verify: `f()?.name` works on both `Result` and `nullable`; mutating through `(immutable_opt?)` is rejected.
