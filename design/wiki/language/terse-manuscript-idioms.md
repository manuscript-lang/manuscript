[Wiki](../index.md) › [Language](index.md)

# Write terse Manuscript

Decision (Chinmay, 2026-11-09): code, examples, and docs use the shortest form the language already offers.

- `print("x")` over `stdout().write("x\n")?`; use `stdout()` only for bytes, no newline, or handled errors.
- `a.length().max(b.length())` over manual `var m` + `if`. (`math`, `string`, and `big` avoid `Int` extension cycles with `max(a, b)`.)
- `[0].repeated(n)`, `(0..n)`, `.map`, `.filter`, `.any`/`.all`, `.sum()`, `.contains`, and `xs.extend(ys)` over manual accumulation loops; `for _round in` for unused loop variables (`_` is reserved).
- `x := if c { a } else { b }` over `var x = a` + reassignment when branches are pure expressions.
- `.is_empty()` over `.length() == 0`; no `== true`; no `else` after `return`.
- `v != null`, `or`, `ok_or`, and `?` over `match` unwrapping; use `m.get_or(key, fallback)` on `Map` rather than chained gets. Inside a `type`'s own `get_or`, do not call `self.get_or` (infinite recursion).
- `"""` multi-line literals over `+ "\n" +` chains.

Apply when: writing examples, stdlib code, docs, or tests (leave `tests/checks/ownership-counts`, `bench/perf`, fuzz fixtures, and intentional verbose-form fixtures untouched).
Evidence: `src/stdlib/`, `tests/lang/`.
Verify: `mn fmt --check`, `make conform`, `make repo-check`.
