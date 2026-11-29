[Wiki](../index.md) › [Language](index.md)

# Immutable bindings are `:=`; `let` and `let (` are removed

Decision (Chinmay, 2026-11-10): `x := e` is the immutable binding (`x T := e` when typed) and `let` no longer exists; `var x = e` is the mutable binding (`var x T = e` when typed), so `:=` always means immutable and `=` binds after `var` (`x T = e` fails with a fix). Destructuring uses `[a, b] := xs` and `{name} := item`; `if v := res { ... }` binds a `Result` payload (rejected for `Optional`, where `v != null` is used); module constants use `NAME := e` / `NAME T := e`. `let (` groups are gone.

Apply when: changing binding grammar, formatter wrapping (`=` or `:=` after pattern), partial-parse recovery (`src/compiler/syntax/partial*.c`), or export hints in `src/compiler/project`.
Evidence: [bindings](../../../documentation/core-language/basics/bindings.md), [grammar](../../../documentation/core-language/basics/grammar.md), `src/compiler/syntax/parse_bind.c`.
Verify: `let x = 1` fails with `'let'` removed diagnostic; `x Int = 1` fails with a `':='` fix; `[a, b] := [1, 2]` parses.
