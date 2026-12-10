[Wiki](../index.md) › [Language](index.md)

# Every block is braced and arrows hold one expression

Decision (2026-11-24): `{ }` opens every block, even one line; indentation carries no meaning and `ms fmt` computes it (tabs on disk). A bare `{ }` statement is not a scope (dropped 2026-11-29; use a helper function). `=>` introduces exactly one expression: match arm, closure (`x => f(x)`, `(a, b) => a + b`, `() => 1`), one-line body (`fn f(x Int) Int => x + 1`). `=> {` is always a block, so a map there needs parentheses. Typed closures keep `fn(v Int) Int { ... }`. Colon suites (`if c:`) are rejected. `} else {` stays on one line.

Apply when: changing the lexer, block or arm parsing, formatter, recovery, diagnostics that print code, or any example.
Evidence: [proposal](../../proposals/braces-and-typed-names.md), [grammar](../../../documentation/core-language/basics/grammar.md), [removed spellings](../../../documentation/core-language/removed-spellings.md), `lex_scan.c` (`brace_is_map`), `format_edits.c`.
Verify: the lexer tells a block `{` from a map `{` by the previous token; no `Newline` after a block close; `x =>` is a closure only after a name or parenthesized list (an arm pattern is never a closure parameter); a doc comment follows the previous declaration's closing `}`; `ms fmt` joins neighbouring names of one type into `a, b T`.
