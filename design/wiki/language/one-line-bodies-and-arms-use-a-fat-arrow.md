[Wiki](../index.md) › [Language](index.md)

# One-line bodies and arms use a fat arrow

Decision (Chinmay, 2026-11-24): `=>` introduces one expression: a one-line function body (`fn f(x Int) Int => x + 1`), a match arm (`ok(v) => v`), and a closure (`x => f(x)`, `(a, b) => a + b`, `() => 1`). A closure with typed parameters or a result keeps `fn` (`fn(v Int) Int => v - 1`). Longer bodies are braced blocks; colon suites (`if c:`, `fn f():`) are rejected ([removed spellings](../../../documentation/core-language/removed-spellings.md)).

Apply when: parsing or formatting closures, arms, or function bodies, writing examples, or changing closure diagnostics.
Evidence: [proposal](../../proposals/braces-and-typed-names.md), [removed spellings](../../../documentation/core-language/removed-spellings.md), `src/compiler/syntax/`.
Verify: `x =>` is a closure only where a name or parenthesized list precedes `=>`; `(a)` stays grouped; an arm pattern is never read as a closure parameter.
